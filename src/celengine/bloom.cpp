// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#include "bloom.h"

#include "render.h"
#include "shadermanager.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>

#include <celimage/image.h>
#include <celutil/logger.h>

namespace gpu = celestia::gpu;
using celestia::util::GetLogger;

bool
celestia::engine::initializeFullscreenQuad(gpu::Device& device, gpu::VertexObject& quad)
{
    using V = gpu::VertexObject;
    constexpr std::array vertices{
        -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f, 1.0f,  0.0f, 1.0f, 1.0f, 1.0f,  1.0f, 1.0f,
    };
    auto buffer = device.createCheckedBuffer(gpu::Buffer::Type::Vertex, sizeof(vertices), gpu::Buffer::Usage::Static);
    if (!buffer)
        return false;
    buffer->setSubData(0, std::as_bytes(std::span{ vertices }));
    quad = device.createVertexObject(V::Primitive::TriangleStrip);
    if (!quad.created())
        return false;
    quad.setCount(4);
    quad.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 2, V::DataType::Float, false, 4 * sizeof(float));
    quad.addVertexBuffer(buffer, CelestiaGLProgram::TextureCoord0AttributeIndex, 2, V::DataType::Float, false,
                         4 * sizeof(float), 2 * sizeof(float));
    return true;
}

bool
Bloom::initialize(gpu::Device& device, unsigned int sceneWidth, unsigned int sceneHeight, float sceneScale,
                  float radius, float glareExposure)
{
    const int levels = std::max(1, static_cast<int>(std::bit_width(std::min(sceneWidth, sceneHeight))) - 4);
    auto width       = std::max(1u, sceneWidth / 2);
    auto height      = std::max(1u, sceneHeight / 2);
    if (!m_levels.empty()
        && (m_levels.front()->width() != width || m_levels.front()->height() != height
            || m_levels.size() != static_cast<std::size_t>(levels)))
        m_levels.clear();
    if (m_levels.empty())
    {
        for (int level = 0; level < levels; ++level)
        {
            auto fbo = device.createRenderTarget(
                width,
                height,
                FramebufferObject::Attachment::Color,
                1,
                true);
            if (!fbo || !fbo->isValid())
            {
                GetLogger()->error("Unable to allocate HDR bloom buffers.\n");
                m_levels.clear();
                return false;
            }
            m_levels.push_back(std::move(fbo));
            if (width == 1 && height == 1)
                break;
            width  = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
    }
    if (!m_quad.created())
    {
        using Sampler = gpu::Sampler;
        m_sampler = device.createSampler({ .wrapS = Sampler::AddressMode::EdgeClamp,
                                           .wrapT = Sampler::AddressMode::EdgeClamp,
                                           .mipFilter = Sampler::MipFilter::None });
        if (!m_sampler)
            return false;

        constexpr auto size = sizeof(BloomParams);
        const auto alignment = device.uniformBufferOffsetAlignment();
        m_borderOffset = (size + alignment - 1) / alignment * alignment;
        m_params = device.createBuffer(gpu::Buffer::Type::Uniform, m_borderOffset + size, gpu::Buffer::Usage::Static);
        if (!m_params)
            return false;

        if (!celestia::engine::initializeFullscreenQuad(device, m_quad))
            return false;
    }
    // Adjacent scene sizes can share the same half-resolution bloom targets.
    if (sceneWidth != m_sceneWidth || sceneHeight != m_sceneHeight || sceneScale != m_sceneScale ||
        radius != m_radius || glareExposure != m_glareExposure)
    {
        BloomParams params{ static_cast<float>(sceneWidth), static_cast<float>(sceneHeight), 0.0f, sceneScale,
                            radius, 4.0f, 1024.0f, 0.18f };
        if (glareExposure > 0.0f)
        {
            // Blend from a solar exposure to shorter, more sensitive stellar rays over 20 stops.
            const float t = std::clamp((std::log2(glareExposure) + 12.0f) / 20.0f, 0.0f, 1.0f);
            params.threshold *= std::pow(0.02f / params.threshold, t);
            params.saturation *= std::pow(0.4f / params.saturation, t);
            params.rayLength = std::lerp(params.rayLength, 0.0825f, t);
        }
        m_params->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
        params.zeroBorder = 1.0f;
        m_params->setSubData(m_borderOffset, std::as_bytes(std::span{ &params, 1 }));
        m_sceneWidth = sceneWidth;
        m_sceneHeight = sceneHeight;
        m_sceneScale = sceneScale;
        m_radius = radius;
        m_glareExposure = glareExposure;
    }
    return true;
}

bool
Bloom::render(Renderer& renderer, const FramebufferObject& scene, float sceneScale)
{
    auto encoder = renderer.createCommandEncoder();
    return encoder && encode(renderer, *encoder, scene, sceneScale) && renderer.device().submit(encoder->finish());
}

bool
Bloom::encode(Renderer& renderer, gpu::CommandEncoder& encoder, const FramebufferObject& scene, float sceneScale)
{
    if (!scene.useFloatColor())
    {
        GetLogger()->error("Bloom requires an HDR scene.\n");
        return false;
    }
    auto *down      = renderer.getShaderManager().getShader(StaticShader::BloomDownsample);
    auto *prefilter = renderer.getShaderManager().getShader(
        StaticShader::BloomDownsample, StaticShaderOptions::BloomPrefilter);
    auto *coarseDown = renderer.getShaderManager().getShader(
        StaticShader::BloomDownsample,
        StaticShaderOptions::BloomCoarse);
    auto *up = renderer.getShaderManager().getShader(StaticShader::BloomUpsample);
    auto *coarseUp = renderer.getShaderManager().getShader(
        StaticShader::BloomUpsample,
        StaticShaderOptions::BloomCoarse);
    if (down == nullptr || prefilter == nullptr || coarseDown == nullptr || up == nullptr
        || coarseUp == nullptr)
    {
        GetLogger()->error("Unable to load HDR bloom shaders.\n");
        return false;
    }
    const bool spikes = renderer.getDiffractionSpikes();
    if (!initialize(renderer.device(), scene.width(), scene.height(), sceneScale, renderer.getBloomRadius(),
                    spikes ? renderer.getEffectiveCameraExposure() : 0.0f))
        return false;

    const auto layout = m_levels.front()->layout();
    const bool transparent = renderer.getTransparentBackground();
    auto prepare = [&](auto& pipeline, const CelestiaGLProgram& shader, gpu::Blend blend = gpu::Blend::Disabled)
    {
        if (!pipeline || &pipeline->program != &shader.shaderProgram() || pipeline->target != layout
            || pipeline->transparentBackground != transparent)
            pipeline = renderer.device().createRenderPipeline(
                { shader.shaderProgram(), m_quad.layout(), layout, { .blend = blend }, transparent });
        return pipeline != nullptr;
    };
    if (!prepare(m_prefilter, *prefilter) || !prepare(m_down, *down) || !prepare(m_coarseDown, *coarseDown)
        || !prepare(m_up, *up, gpu::Blend::PremultipliedAlpha)
        || !prepare(m_coarseUp, *coarseUp, gpu::Blend::PremultipliedAlpha))
        return false;

    auto* glare = spikes && m_levels.size() > 2
        ? renderer.getShaderManager().getShader(StaticShader::BloomGlare) : nullptr;
    if (glare && !m_starburst)
    {
        using Texture = gpu::SampledTexture;
        using Sampler = gpu::Sampler;
        m_starburst = renderer.device().createSampledTexture(Texture::Type::Image2D,
            { .wrapS = Sampler::AddressMode::EdgeClamp, .wrapT = Sampler::AddressMode::EdgeClamp,
              .mipFilter = Sampler::MipFilter::None });
        if (auto image = celestia::engine::Image::loadPixels("effects/bloomglare.png"); image && m_starburst)
        {
            image->forceLinear();
            m_starburst->upload(*image, Texture::Mipmaps::None);
        }
    }
    if (glare && (!m_starburst || !m_starburst->isSampleable() || !prepare(m_glare, *glare, gpu::Blend::Additive)))
        glare = nullptr;

    const auto* source = &scene;
    for (std::size_t i = 0; i < m_levels.size(); ++i)
    {
        auto &target = *m_levels[i];
        const auto& pipeline = i == 0 ? m_prefilter : i + 3 >= m_levels.size() ? m_coarseDown : m_down;
        if (!downsample(encoder, target, *source, *pipeline, *m_sampler, m_quad, i == 0 ? m_params.get() : nullptr))
        {
            GetLogger()->error("Unable to encode HDR bloom downsample pass.\n");
            return false;
        }
        source = &target;
    }

    for (std::size_t i = m_levels.size() - 1; i > 0; --i)
    {
        auto *program = i + 2 >= m_levels.size() ? coarseUp : up;
        auto &target = *m_levels[i - 1];
        // The eighth-resolution level is free after the quarter-resolution blend.
        // Detect peaks from the still-sharp prefilter, independent of bloom radius.
        if (glare && i == 1 && !downsample(encoder, *m_levels[2], target, *m_coarseDown, *m_sampler, m_quad, nullptr))
            glare = nullptr;
        auto* pass = encoder.beginRenderPass({ target });
        if (!pass)
        {
            GetLogger()->error("Unable to bind HDR bloom upsample buffer.\n");
            return false;
        }
        const auto& pipeline = i + 2 >= m_levels.size() ? m_coarseUp : m_up;
        const bool zeroBorder = i + 1 == m_levels.size();
        const bool ok = program->bindPipeline(*pass, *pipeline)
            && pass->setUniformBuffer(BloomParams::Slot, *m_params, zeroBorder ? m_borderOffset : 0)
            && pass->setColorTexture(0, *m_levels[i], *m_sampler) && pass->draw(m_quad);
        if (ok && glare && i == 1)
        {
            const auto& input = *m_levels[2];
            const int layers = renderer.getLensFlare() ? 2 : 1;
            const int instances = input.width() * input.height() * layers;
            if (glare->bindPipeline(*pass, *m_glare)
                && pass->setUniformBuffer(BloomParams::Slot, *m_params)
                && pass->setColorTexture(0, input, *m_sampler)
                && pass->setTexture(3, *m_starburst, *m_sampler))
                (void)pass->draw(m_quad, instances);
        }
        if (!pass->end() || !ok)
            return false;
    }
    return true;
}
