// SPDX-License-Identifier: GPL-2.0-or-later

struct OverlayVertex
{
    Eigen::Vector4f position;
    Eigen::Vector4f color;
    Eigen::Vector4f uv;
};

gpu::ColorBlend::Factor BlendFactor(GLenum factor)
{
    using Factor = gpu::ColorBlend::Factor;
    switch (factor)
    {
    // Lua has no blend-color setter, so the constant remains zero.
    case GL_ONE_MINUS_CONSTANT_COLOR:
    case GL_ONE_MINUS_CONSTANT_ALPHA:
    case GL_ONE: return Factor::One;
    case GL_SRC_COLOR: return Factor::Src;
    case GL_ONE_MINUS_SRC_COLOR: return Factor::InverseSrc;
    case GL_SRC_ALPHA: return Factor::SrcAlpha;
    case GL_ONE_MINUS_SRC_ALPHA: return Factor::InverseSrcAlpha;
    case GL_DST_ALPHA: return Factor::DstAlpha;
    case GL_ONE_MINUS_DST_ALPHA: return Factor::InverseDstAlpha;
    case GL_DST_COLOR: return Factor::Dst;
    case GL_ONE_MINUS_DST_COLOR: return Factor::InverseDst;
    case GL_SRC_ALPHA_SATURATE: return Factor::SrcAlphaSaturated;
    default: return Factor::Zero;
    }
}

void DrawOverlay(celestia::engine::OverlayRenderer& overlay, LuaDrawResources& resources,
                 gpu::VertexObject::Primitive primitive, bool textured, bool colored)
{
    using Primitive = gpu::VertexObject::Primitive;
    using Type = gpu::VertexObject::DataType;
    auto* pass = overlay.pass();
    if (!pass || (textured && (!resources.texture || !resources.texture->isSingleTile2D())))
        return;

    // Keep the homogeneous position for perspective-correct interpolation. Only
    // points and wide lines need offsets in framebuffer pixels.
    const Eigen::Matrix4f mvp = fpcProjection() * fpcModelView();
    const bool borderS = textured && resources.sampler->wrapS == Texture::BorderClamp;
    const bool borderT = textured && resources.sampler->wrapT == Texture::BorderClamp;
    const bool border = borderS || borderT;
    gpu::Sampler sampler;
    Eigen::Vector4f color = resources.color;
    if (textured)
    {
        color.setOnes();
        sampler = *resources.sampler;
        sampler.anisotropy = std::clamp(sampler.anisotropy, 1, 16);
        if (borderS)
            sampler.wrapS = Texture::EdgeClamp;
        if (borderT)
            sampler.wrapT = Texture::EdgeClamp;
        // A single-level image can use linear mip filtering to retain anisotropy.
        if (resources.singleLevel)
            sampler.mipFilter = gpu::Sampler::MipFilter::Linear;
        if (sampler.minFilter != gpu::Sampler::Filter::Linear || sampler.magFilter != gpu::Sampler::Filter::Linear ||
            sampler.mipFilter != gpu::Sampler::MipFilter::Linear)
            sampler.anisotropy = 1;
    }
    if (border)
    {
        // The texture shader ignores gl.Color, leaving this attribute free for border parameters.
        color.x() = sampler.magFilter == gpu::Sampler::Filter::Linear ? 1.f : 0.f;
        color.y() = sampler.minFilter == gpu::Sampler::Filter::Linear ? 1.f : 0.f;
        color.z() = resources.texture->hasAlpha() ? 0.f : 1.f;
        // 0: base level, 1: nearest mip, 2+: trilinear with up to w - 1 taps.
        using Mip = gpu::Sampler::MipFilter;
        if (sampler.mipFilter == Mip::None)
            color.w() = 0.f;
        else if (sampler.mipFilter == Mip::Nearest)
            color.w() = 1.f;
        else
            color.w() = 1.f + sampler.anisotropy;
    }
    std::array<OverlayVertex, vertices.size()> input;
    const bool lines = primitive == Primitive::Lines || primitive == Primitive::LineStrip || primitive == Primitive::LineLoop;
    for (int i = 0; i < gVertexCounter; ++i)
    {
        const auto& v = vertices[i];
        auto& out = input[i];
        out.position = mvp * Eigen::Vector4f(v.x, v.y, 0, 1);
        // Match GL's lower-row tie break at exact pixel boundaries.
        if (lines || primitive == Primitive::Points)
            out.position.y() -= out.position.w() / (128.f * pass->target()->height());
        out.color = colored && !textured ? Eigen::Vector4f(v.r, v.g, v.b, v.a) : color;
        out.uv = { v.u, v.v, borderS ? 1.f : 0.f, borderT ? 1.f : 0.f };
    }
    std::array<OverlayVertex, vertices.size() * 6> expanded;
    std::span<OverlayVertex> data = std::span(input).first(gVertexCounter);
    std::size_t count = 0;
    if (primitive == Primitive::TriangleFan)
    {
        for (int i = 2; i < gVertexCounter; ++i)
        {
            expanded[count++] = input[0];
            expanded[count++] = input[i - 1];
            expanded[count++] = input[i];
        }
        primitive = Primitive::Triangles;
        data = std::span(expanded).first(count);
    }
    else if (primitive == Primitive::Points || (resources.lineWidth >= 1.5f && lines))
    {
        const Eigen::Vector2f size(pass->target()->width(), pass->target()->height());
        auto offset = [&](OverlayVertex v, const Eigen::Vector2f& delta)
        {
            v.position.head<2>() += delta.cwiseQuotient(size) * v.position.w();
            return v;
        };
        const bool points = primitive == Primitive::Points;
        const float pointWidth = std::max(1.f, std::round(g_pointSize));
        const int end = points || primitive == Primitive::LineLoop ? gVertexCounter : gVertexCounter - 1;
        for (int i = 0; i < end; i += primitive == Primitive::Lines ? 2 : 1)
        {
            auto a = input[i];
            auto b = input[points ? i : (i + 1) % gVertexCounter];
            Eigen::Vector2f normal;
            if (points)
            {
                a = offset(a, { -pointWidth, 0 });
                b = offset(b, { pointWidth, 0 });
                normal = { 0, pointWidth };
            }
            else
            {
                // Clip at the GL near plane before choosing a screen-space axis.
                const float da = a.position.z() + a.position.w();
                const float db = b.position.z() + b.position.w();
                if (da < 0 && db < 0)
                    continue;
                if (da < 0 || db < 0)
                {
                    const float t = da / (da - db);
                    auto& clipped = da < 0 ? a : b;
                    clipped.position = a.position + t * (b.position - a.position);
                    clipped.color = a.color + t * (b.color - a.color);
                    clipped.uv = a.uv + t * (b.uv - a.uv);
                }
                if (a.position.w() <= 0 || b.position.w() <= 0)
                    continue;
                const Eigen::Vector2f line = size.cwiseProduct(b.position.head<2>() / b.position.w() -
                                                               a.position.head<2>() / a.position.w());
                // Aliased GL replicates the line along the minor framebuffer axis.
                const float width = std::round(resources.lineWidth);
                if (std::abs(line.x()) >= std::abs(line.y()))
                    normal = { 0, std::copysign(width, line.x()) };
                else
                    normal = { -std::copysign(width, line.y()), 0 };
            }
            expanded[count++] = offset(a, -normal);
            expanded[count++] = offset(b, -normal);
            expanded[count++] = offset(b, normal);
            expanded[count++] = offset(a, -normal);
            expanded[count++] = offset(b, normal);
            expanded[count++] = offset(a, normal);
        }
        primitive = Primitive::Triangles;
        data = std::span(expanded).first(count);
    }
    else if (primitive == Primitive::LineLoop)
    {
        std::copy(data.begin(), data.end(), expanded.begin());
        expanded[data.size()] = input[0];
        data = std::span(expanded).first(data.size() + 1);
        primitive = Primitive::LineStrip;
    }
    if (data.empty())
        return;

    // Queue writes precede command submission: each draw needs a distinct range.
    constexpr std::size_t Capacity = 1024;
    auto cursor = overlay.scriptVertex;
    if (cursor % Capacity + data.size() > Capacity)
        cursor += Capacity - cursor % Capacity;
    if (cursor / Capacity == resources.pages.size())
    {
        auto& page = resources.pages.emplace_back();
        auto& device = overlay.renderer.device();
        page.buffer = device.createBuffer(gpu::Buffer::Type::Vertex, Capacity * sizeof(OverlayVertex),
                                          gpu::Buffer::Usage::Stream);
        if (!page.buffer)
            return;
        page.layout = device.createVertexObject(primitive);
        page.layout.addVertexBuffer(page.buffer, 0, 4, Type::Float, false, sizeof(OverlayVertex), offsetof(OverlayVertex, position));
        page.layout.addVertexBuffer(page.buffer, 2, 4, Type::Float, false, sizeof(OverlayVertex), offsetof(OverlayVertex, uv));
        page.layout.addVertexBuffer(page.buffer, 8, 4, Type::Float, false, sizeof(OverlayVertex), offsetof(OverlayVertex, color));
    }
    auto& page = resources.pages[cursor / Capacity];
    if (!page.buffer)
        return;
    page.layout.setPrimitive(primitive);
    page.layout.setCount(static_cast<int>(data.size()));
    auto options = textured ? StaticShaderOptions::BaseMap : StaticShaderOptions::None;
    if (border)
        options |= StaticShaderOptions::BorderClamp;
    auto* shader = overlay.renderer.getShaderManager().getShader(StaticShader::ScriptOverlay, options);
    if (!shader)
        return;
    std::optional<gpu::ColorBlend> blend;
    if (g_blendEnabled)
        blend = gpu::ColorBlend{ BlendFactor(g_blendSrc), BlendFactor(g_blendDst) };
    auto& device = overlay.renderer.device();
    auto& program = shader->shaderProgram();
    const bool transparent = overlay.renderer.getTransparentBackground();
    auto pipeline = std::find_if(resources.pipelines.begin(), resources.pipelines.end(), [&](const auto& p)
    {
        return &p->program == &program && p->colorBlend == blend && p->target == pass->targetLayout() &&
               p->transparentBackground == transparent &&
               p->accepts(page.layout.layout());
    });
    if (pipeline == resources.pipelines.end())
    {
        gpu::PipelineDescriptor desc{ program, page.layout.layout(), pass->targetLayout(), {}, transparent, true };
        desc.colorBlend = blend;
        auto p = device.createRenderPipeline(desc);
        if (!p)
            return;
        pipeline = resources.pipelines.insert(pipeline, std::move(p));
    }
    if (textured)
    {
        auto* texture = resources.texture->getTile(0, 0, 0).texture;
        auto [it, inserted] = resources.samplers.try_emplace(sampler);
        if (inserted)
            it->second = device.createSampler(it->first);
        if (!texture || !it->second || !pass->setTexturedPipeline(**pipeline, *texture, *it->second))
            return;
    }
    else if (!pass->setPipeline(**pipeline))
    {
        return;
    }
    const auto first = cursor % Capacity;
    page.buffer->setSubData(first * sizeof(OverlayVertex), std::as_bytes(data));
    if (!pass->draw(page.layout, 1, static_cast<int>(first)))
        return;
    cursor += data.size();
    // The encoder tracks trailing stride padding for each line-strip attribute.
    if (primitive == Primitive::LineStrip && cursor % Capacity != 0)
        ++cursor;
    overlay.scriptVertex = cursor;
}
