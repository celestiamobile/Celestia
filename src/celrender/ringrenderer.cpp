// ringrenderer.cpp
//
// Copyright (C) 2006-2024, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "ringrenderer.h"
#include "ringslice.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

#include <Eigen/Core>

#include <celengine/body.h>
#include <celengine/lightenv.h>
#include <celengine/render.h>
#include <celrender/rasterstate.h>
#include <celengine/renderinfo.h>
#include <celengine/shadermanager.h>
#include <celengine/surfaceparams.h>
#include <celengine/texmanager.h>
#include <celengine/texture.h>
#include <celmath/mathlib.h>

namespace celestia::render
{

namespace
{

constexpr float SegmentSizeThreshold = 30.0f;
constexpr std::uint32_t BaseSectionCount = UINT32_C(180);

struct RingVertex
{
    std::array<float, 3>  pos;
    std::array<unsigned short, 2> tex;
};

ShaderProperties
createShaderProperties(const LightingState& ls,
                       const Texture* ringsTex,
                       bool renderShadow)
{
    // Set up the shader properties for ring rendering
    ShaderProperties shadprop;
    shadprop.lightModel = LightingModel::RingIllumModel;
    shadprop.nLights = static_cast<std::uint16_t>(std::min(ls.nLights, MaxShaderLights));

    if (renderShadow)
    {
        // Set one shadow (the planet's) per light
        for (unsigned int li = 0; li < shadprop.nLights; li++)
            shadprop.setEclipseShadowCountForLight(li, 1);
    }

    if (ringsTex != nullptr)
        shadprop.texUsage = TexUsage::DiffuseTexture;

    return shadprop;
}

void
setUpShadowParameters(CelestiaGLProgram* prog,
                      const LightingState& ls,
                      float planetOblateness,
                      engine::RingParams* params)
{
    unsigned int lightCount = std::min(ls.nLights, MaxShaderLights);
    for (unsigned int li = 0; li < lightCount; li++)
    {
        const DirectionalLight& light = ls.lights[li];

        // Compute the projection vectors based on the sun direction.
        Eigen::Vector3f axis = Eigen::Vector3f::UnitY().cross(light.direction_obj);
        float cosAngle = Eigen::Vector3f::UnitY().dot(light.direction_obj);
        if (axis.isZero())
            axis = Eigen::Vector3f::UnitX();
        else
            axis.normalize();

        float tScale = 1.0f;
        if (planetOblateness != 0.0f)
        {
            // For oblate planets, the size of the shadow volume will vary
            // based on the light direction.

            // A vertical slice of the planet is an ellipse
            float a = 1.0f;                          // semimajor axis
            float b = a * (1.0f - planetOblateness); // semiminor axis
            float ecc2 = 1.0f - (b * b) / (a * a);   // square of eccentricity

            // Calculate the radius of the ellipse at the incident angle of the
            // light on the ring plane + 90 degrees.
            float r = a * std::sqrt((1.0f - ecc2) /
                                    (1.0f - ecc2 * math::square(cosAngle)));

            tScale *= a / r;
        }

        // The s axis is perpendicular to the shadow axis in the plane of the
        // of the rings, and the t axis completes the orthonormal basis.
        Eigen::Vector3f sAxis = axis * 0.5f;
        Eigen::Vector3f tAxis = (axis.cross(light.direction_obj)) * 0.5f * tScale;
        Eigen::Vector4f texGenS;
        texGenS.head(3) = sAxis;
        texGenS[3] = 0.5f;
        Eigen::Vector4f texGenT;
        texGenT.head(3) = tAxis;
        texGenT[3] = 0.5f;

        // r0 and r1 determine the size of the planet's shadow and penumbra
        // on the rings.
        // A more accurate ring shadow calculation would set r1 / r0
        // to the ratio of the apparent sizes of the planet and sun as seen
        // from the rings. Even more realism could be attained by letting
        // this ratio vary across the rings, though it may not make enough
        // of a visual difference to be worth the extra effort.
        float r0 = 0.24f;
        float r1 = 0.25f;
        float bias = 1.0f / (1.0f - r1 / r0);

        prog->shadows[li][0].texGenS = texGenS;
        prog->shadows[li][0].texGenT = texGenT;
        prog->shadows[li][0].maxDepth = 1.0f;
        prog->shadows[li][0].falloff = bias / r0;
        if (params)
        {
            params->s[li] = texGenS;
            params->t[li] = texGenT;
            params->settings.x() = bias / r0;
        }
    }
}

} // end unnamed namespace

RingRenderer::RingRenderer(Renderer& _renderer) : renderer(_renderer)
{
    // Initialize section scales
    std::uint32_t nSections = BaseSectionCount;
    for (unsigned int i = 0; i < RingRenderer::nLODs - 1; ++i)
    {
        sectionScales[i] = static_cast<float>(std::tan(std::numbers::pi / static_cast<double>(nSections)));
        nSections <<= 1;
    }
}

// Render a planetary ring system
void
RingRenderer::renderRings(const RingSystem& rings,
                          const RenderInfo& ri,
                          const LightingState& ls,
                          float planetRadius,
                          float planetOblateness,
                          bool renderShadow,
                          float segmentSizeInPixels,
                          const Matrices &m,
                          bool inside,
                          RingRenderHalf renderHalf,
                          float atmosphereRadius,
                          float nearPlaneDistance,
                          float farPlaneDistance,
                          bool excludeFar,
                          gpu::RenderPassEncoder* pass)
{
    float inner = rings.innerRadius / planetRadius;
    float outer = rings.outerRadius / planetRadius;
    Texture* ringsTex = renderer.getTextureManager()->find(rings.texture);
    if (pass && ringsTex && !ringsTex->isSingleTile2D())
        ringsTex = nullptr;

    std::optional<Eigen::Matrix3d> screen;
    if (!inside && outer > inner && (*m.projection)(3, 2) == -1.0f &&
        farPlaneDistance > 0.0f && renderer.isRingStencilEnabled() &&
        (!pass || (pass->targetLayout().depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8 &&
                   stencilReference < 255)))
        screen = detail::ringFromNdc(*m.projection, *m.modelview);

    // A tiny orbit near plane can round a finite perspective far plane away.
    bool clipFarPlane = !screen && (*m.projection)(2, 2) == -1.0f && (*m.projection)(3, 2) == -1.0f;
    // Dawn selects shadows and far clipping through uniforms, not shader variants.
    ShaderProperties shadprop = createShaderProperties(ls, ringsTex, renderShadow && !pass);
    if (screen)
        shadprop.texUsage |= TexUsage::ScreenRing;
    if (clipFarPlane && !pass)
        shadprop.texUsage |= TexUsage::ClipFarPlane;

    // Get a shader for the current rendering configuration
    auto* prog = renderer.getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);

    engine::SurfaceParams lights;
    prog->setLightParameters(ls, ri.color.toVector3(), ri.specularColor.toVector3(), Eigen::Vector3f::Zero(),
                             ri.color.alpha(), false, 1.0f, pass ? &lights : nullptr);
    prog->eyePosition = ri.eyePos_obj;

    prog->ringRadius = inner;
    prog->ringWidth = outer - inner;

    float ringHalf = 0.0f;
    switch (renderHalf)
    {
    case RingRenderHalf::Near:
        ringHalf = 1.0f;
        break;
    case RingRenderHalf::Far:
        ringHalf = -1.0f;
        break;
    case RingRenderHalf::Both:
        break;
    }
    prog->ringHalf = ringHalf;
    prog->ringAtmosphereRadius = atmosphereRadius;

    engine::RingParams params;
    if (pass)
    {
        params.modelView = *m.modelview;
        params.projection = *m.projection;
        params.mvp = params.projection * params.modelView;
        params.ambient << ls.ambientColor.cwiseProduct(ri.color.toVector3()), renderer.getEffectiveCameraExposure();
        params.eye << ri.eyePos_obj, 0.0f;
        params.dimensions << inner, outer - inner, ringHalf, atmosphereRadius;
        params.farPlane.setZero();
        params.settings.setZero();
        params.fromPixel.fill(Eigen::Vector4f::Zero());
        params.direction.fill(Eigen::Vector4f::Zero());
        params.diffuse.fill(Eigen::Vector4f::Zero());
        params.s.fill(Eigen::Vector4f::Zero());
        params.t.fill(Eigen::Vector4f::Zero());
        std::copy_n(lights.direction.begin(), shadprop.nLights, params.direction.begin());
        std::copy_n(lights.diffuse.begin(), shadprop.nLights, params.diffuse.begin());
    }
    if (clipFarPlane)
    {
        Eigen::Vector4f farClipPlane = m.modelview->row(2).transpose();
        farClipPlane.w() += farPlaneDistance;
        prog->ringFarClipPlane = farClipPlane;
        if (pass)
            params.farPlane = farClipPlane;
    }

    setUpShadowParameters(prog, ls, planetOblateness, pass && renderShadow ? &params : nullptr);

    if (ringsTex != nullptr && !pass)
        ringsTex->bind();

    // Determine level of detail
    std::uint32_t nSections = BaseSectionCount;
    unsigned int level = 0;
    for (level = 0U; level < nLODs - 1U; ++level)
    {
        if (float s = segmentSizeInPixels * sectionScales[level]; s < SegmentSizeThreshold)
            break;

        nSections <<= 1;
    }

    Renderer::PipelineState ps;
    ps.blend = Renderer::Blend::Alpha;
    ps.depthTest = true;
    ps.depthMask = inside;
    if (!pass)
        renderer.setPipelineState(ps);
    else if (!vertexObjects[level].created())
        initializeLOD(level, nSections);

    if (screen)
    {
        renderScreenRing(*prog, level, nSections, m, *screen, inner, outer,
                         nearPlaneDistance, farPlaneDistance, excludeFar, pass, &params, ringsTex);
        return;
    }

    if (pass)
        draw(*pass, *prog, vertexObjects[level], params, ringsTex, ps, gpu::StencilMode::Disabled);
    else
        renderLOD(level, nSections);
}

bool
RingRenderer::draw(gpu::RenderPassEncoder& pass, CelestiaGLProgram& prog, gpu::VertexObject& vao,
                   const engine::RingParams& params, Texture* texture, gpu::PipelineState state, gpu::StencilMode stencil)
{
    const auto& shader = prog.shaderProgram();
    auto layout = vao.layout();
    auto transparent = renderer.getTransparentBackground();
    auto it = std::find_if(pipelines.begin(), pipelines.end(), [&](const auto& p)
    {
        return p.shader == &shader && p.state == state && p.transparent == transparent &&
               p.target == pass.targetLayout() && p.stencil == stencil;
    });
    if (it == pipelines.end())
    {
        gpu::PipelineDescriptor desc{ shader, layout, pass.targetLayout(), state, transparent };
        desc.stencil = stencil;
        it = pipelines.insert(it, { &shader, desc.target, state, transparent, stencil,
                                    renderer.device().createRenderPipeline(desc) });
    }
    if (!it->pipeline || !pass.setPipeline(*it->pipeline))
        return false;
    if (stencil != gpu::StencilMode::Disabled)
        pass.setStencilReference(stencilReference);
    if (texture)
    {
        if (!sampler)
            sampler = renderer.device().createSampler({ .wrapS = Texture::EdgeClamp, .wrapT = Texture::EdgeClamp,
                                                        .anisotropy = engine::GetTextureAnisotropy() });
        auto* tile = texture->getTile(0, 0, 0).texture;
        if (!sampler || !tile || !pass.setTexture(0, *tile, *sampler))
            return false;
    }
    if (nextUniform == uniforms.size())
        uniforms.push_back(renderer.device().createBuffer(gpu::Buffer::Type::Uniform, sizeof(params),
                                                          gpu::Buffer::Usage::Stream));
    auto& buffer = uniforms[nextUniform++];
    if (!buffer)
        return false;
    buffer->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
    return pass.setUniformBuffer(engine::RingParams::Slot, *buffer) && pass.draw(vao);
}

gpu::VertexObject*
RingRenderer::uploadSlice(const Eigen::Matrix3d& fromNdc, const Matrices& m, float outer,
                          float nearDistance, float farDistance, bool excludeFar)
{
    using detail::RingSlicePart;
    std::array<std::array<float, 3>, 36> triangles;
    std::size_t count = 0;
    for (auto part : {RingSlicePart::Surface, RingSlicePart::NearFringe, RingSlicePart::FarFringe})
    {
        const auto slice = detail::makeRingSlice(fromNdc, *m.modelview, *m.projection, nearDistance, farDistance,
                                                 excludeFar, outer, part);
        for (std::size_t j = 2; j < slice.count; ++j)
        {
            triangles[count++] = slice.vertices[0];
            triangles[count++] = slice.vertices[j - 1];
            triangles[count++] = slice.vertices[j];
        }
    }
    if (count == 0)
        return nullptr;

    auto& device = renderer.device();
    const bool deferred = device.requiresExplicitPasses();
    if (nextSlice == slices.size())
    {
        auto& slice = slices.emplace_back();
        slice.buffer = deferred
            ? device.createBuffer(gpu::Buffer::Type::Vertex, sizeof(triangles), gpu::Buffer::Usage::Stream)
            : device.createBuffer(gpu::Buffer::Type::Vertex);
        if (slice.buffer)
        {
            slice.object = device.createVertexObject(gpu::VertexObject::Primitive::Triangles);
            slice.object.addVertexBuffer(slice.buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
                                         gpu::VertexObject::DataType::Float, false, 3 * sizeof(float), 0);
        }
    }
    // Explicit draws retain their slice until submission. GL can reuse the first one.
    auto& slice = slices[deferred ? nextSlice++ : 0];
    if (!slice.buffer)
        return nullptr;
    const auto data = std::as_bytes(std::span{triangles}.first(count));
    if (deferred)
        slice.buffer->setSubData(0, data);
    else
        slice.buffer->setData(data, gpu::Buffer::Usage::Stream);
    slice.object.setCount(static_cast<int>(count));
    return &slice.object;
}

void
RingRenderer::stampSilhouette(CelestiaGLProgram& prog, unsigned int level, std::uint32_t nSections)
{
    // Overlapping fragments set the same bit; neither color nor scene depth is touched.
    gpu::beginStencilWrite(1);
    gpu::setDepthTest(false);
    const auto colorMask = gpu::colorMask();
    gpu::setColorMask({});
    prog.ringPass = 0.f;
    renderLOD(level, nSections);
    gpu::setColorMask(colorMask);
    gpu::setDepthTest(true);
}

void
RingRenderer::renderScreenRing(CelestiaGLProgram& prog, unsigned int level, std::uint32_t nSections, const Matrices& m,
                               const Eigen::Matrix3d& fromNdc, float inner, float outer,
                               float nearDistance, float farDistance, bool excludeFar,
                               gpu::RenderPassEncoder* pass, engine::RingParams* params, Texture* texture)
{
    std::array<int, 4> vp;
    renderer.getViewport(vp);
    if (vp[2] <= 0 || vp[3] <= 0)
        return;
    auto* slice = uploadSlice(fromNdc, m, outer, nearDistance, farDistance, excludeFar);
    if (!slice)
        return;

    Eigen::Matrix3d ndc;
    ndc << 2.0 / vp[2], 0, -1.0 - 2.0 * vp[0] / vp[2],
           0, 2.0 / vp[3], -1.0 - 2.0 * vp[1] / vp[3],
           0, 0, 1;
    Coverage stamp{*m.projection * *m.modelview, vp, inner, outer, level};
    // The stencil vertex shader replaces clip Z, so depth partitions can share the silhouette.
    stamp.mvp.row(2).setZero();
    if (pass)
    {
        if (coverage != stamp)
        {
            ShaderProperties mask;
            mask.lightModel = LightingModel::RingIllumModel;
            auto* silhouette = renderer.getShaderManager().getShader(mask);
            ++stencilReference;
            coverage.reset();
            params->settings.y() = 1.0f;
            if (!silhouette || !draw(*pass, *silhouette, vertexObjects[level], *params, nullptr, {}, gpu::StencilMode::Write))
                return;
            params->settings.y() = 0.0f;
            coverage = stamp;
        }
        // WebGPU reports fragment positions from the top of the attachment.
        ndc(1, 2) += ndc(1, 1) * pass->target()->height();
        ndc(1, 1) = -ndc(1, 1);
        Eigen::Matrix3f fromPixel = (fromNdc * ndc).cast<float>();
        for (int i = 0; i < 3; ++i)
            params->fromPixel[i] << fromPixel.col(i), 0.0f;
        draw(*pass, prog, *slice, *params, texture, { gpu::Blend::Alpha, true, false }, gpu::StencilMode::Test);
        return;
    }
    prog.ringFromPixel = (fromNdc * ndc).cast<float>().eval();
    const auto mode = gpu::polygonMode();
    const bool reusable = !gpu::scissorEnabled() && mode == gpu::PolygonMode::Fill;
    if (!reusable || coverage != stamp)
    {
        stampSilhouette(prog, level, nSections);
        coverage = reusable ? std::optional{stamp} : std::nullopt;
    }
    // Rasterization, not a per-pixel discard, decides which samples belong to this interval.
    gpu::testStencil(1);
    prog.ringPass = 1.f;
    if (mode != gpu::PolygonMode::Fill)
        gpu::setPolygonMode(gpu::PolygonMode::Fill);
    gpu::setCulling(false);
    gpu::ImmediatePass(renderer.device()).draw(*slice);
    gpu::setCulling(true);
    if (mode != gpu::PolygonMode::Fill)
        gpu::setPolygonMode(mode);
    gpu::disableStencil();
}

void
RingRenderer::initializeLOD(unsigned int level, std::uint32_t nSections)
{
    std::vector<RingVertex> ringCoord;
    ringCoord.reserve(2 * nSections);

    constexpr float angle = 2.0f * std::numbers::pi_v<float>;
    for (std::uint32_t i = 0; i <= nSections; i++)
    {
        float theta = angle * static_cast<float>(i) / static_cast<float>(nSections);
        float s, c;
        math::sincos(theta, s, c);

        RingVertex vertex;
        // inner point
        vertex.pos[0] = c;
        vertex.pos[1] = 0.0f;
        vertex.pos[2] = s;
        vertex.tex[0] = 0;
        vertex.tex[1] = 0;
        ringCoord.push_back(vertex);

        // outer point
        vertex.tex[0] = 1;
        ringCoord.push_back(vertex);
    }

    auto bo = renderer.device().createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{ringCoord}));
    auto& vo = vertexObjects[level];
    vo = renderer.device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
    vo.setCount(static_cast<int>((nSections + 1) * 2))
      .addVertexBuffer(bo,
                       CelestiaGLProgram::TextureCoord0AttributeIndex,
                       2,
                       gpu::VertexObject::DataType::UnsignedShort,
                       false,
                       sizeof(RingVertex),
                       offsetof(RingVertex, tex))
      .addVertexBuffer(bo,
                       CelestiaGLProgram::VertexCoordAttributeIndex,
                       3,
                       gpu::VertexObject::DataType::Float,
                       false,
                       sizeof(RingVertex),
                       offsetof(RingVertex, pos));
}

void
RingRenderer::renderLOD(unsigned int level, std::uint32_t nSections)
{
    if (!vertexObjects[level].created())
        initializeLOD(level, nSections);
    gpu::setCulling(false);
    gpu::ImmediatePass(renderer.device()).draw(vertexObjects[level]);
    gpu::setCulling(true);
}

} // end namespace celestia::render
