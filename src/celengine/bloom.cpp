// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#include "bloom.h"

#include "render.h"
#include "shadermanager.h"

#include <algorithm>
#include <array>
#include <bit>
#include <celutil/logger.h>
#include <span>

namespace gpu = celestia::gpu;
using celestia::util::GetLogger;

bool
Bloom::initialize(gpu::Device& device, unsigned int sceneWidth, unsigned int sceneHeight)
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
            if (!fbo->isValid())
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

        if (device.prefersUniformBuffers())
        {
            constexpr auto size = sizeof(BloomUpsampleParams);
            const auto alignment = device.uniformBufferOffsetAlignment();
            m_borderOffset = (size + alignment - 1) / alignment * alignment;
            m_params = device.createBuffer(gpu::Buffer::Type::Uniform, m_borderOffset + size, gpu::Buffer::Usage::Static);
            if (!m_params)
                return false;
        }

        constexpr std::array vertices{
            -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f,
            -1.0f, 1.0f,  0.0f, 1.0f, 1.0f, 1.0f,  1.0f, 1.0f,
        };
        m_quad      = device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
        auto buffer = device.createBuffer(
            gpu::Buffer::Type::Vertex,
            std::as_bytes(std::span{ vertices }),
            gpu::Buffer::Usage::Static);
        m_quad.setCount(4);
        m_quad.addVertexBuffer(
            buffer,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            2,
            gpu::VertexObject::DataType::Float,
            false,
            4 * sizeof(float),
            0);
        m_quad.addVertexBuffer(
            buffer,
            CelestiaGLProgram::TextureCoord0AttributeIndex,
            2,
            gpu::VertexObject::DataType::Float,
            false,
            4 * sizeof(float),
            2 * sizeof(float));
    }
    // Adjacent scene sizes can share the same half-resolution bloom targets.
    if (m_params && (sceneWidth != m_sceneWidth || sceneHeight != m_sceneHeight))
    {
        BloomUpsampleParams params{ static_cast<float>(sceneWidth), static_cast<float>(sceneHeight), 0.0f };
        m_params->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
        params.zeroBorder = 1.0f;
        m_params->setSubData(m_borderOffset, std::as_bytes(std::span{ &params, 1 }));
        m_sceneWidth = sceneWidth;
        m_sceneHeight = sceneHeight;
    }
    return true;
}

bool
Bloom::render(Renderer &renderer, const FramebufferObject &scene)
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
    if (!initialize(renderer.device(), scene.width(), scene.height()))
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

    auto encoder = renderer.createCommandEncoder();
    if (!encoder)
        return false;

    const auto* source = &scene;
    for (std::size_t i = 0; i < m_levels.size(); ++i)
    {
        auto *program = i == 0 ? prefilter : i + 3 >= m_levels.size() ? coarseDown : down;
        auto &target = *m_levels[i];
        auto* pass = encoder->beginRenderPass({ target, { .discard = gpu::Attachment::Color } });
        if (!pass)
        {
            GetLogger()->error("Unable to bind HDR bloom downsample buffer.\n");
            return false;
        }
        const auto& pipeline = i == 0 ? m_prefilter : i + 3 >= m_levels.size() ? m_coarseDown : m_down;
        if (!program->bindPipeline(*pass, *pipeline)
            || !pass->setColorTexture(0, *source, *m_sampler) || !pass->draw(m_quad) || !pass->end())
            return false;
        source = &target;
    }

    CelestiaGLProgram* activeUp = nullptr;
    for (std::size_t i = m_levels.size() - 1; i > 0; --i)
    {
        auto *program = i + 2 >= m_levels.size() ? coarseUp : up;
        auto &target = *m_levels[i - 1];
        auto* pass = encoder->beginRenderPass({ target });
        if (!pass)
        {
            GetLogger()->error("Unable to bind HDR bloom upsample buffer.\n");
            return false;
        }
        const auto& pipeline = i + 2 >= m_levels.size() ? m_coarseUp : m_up;
        if (!program->bindPipeline(*pass, *pipeline))
            return false;
        const bool zeroBorder = i + 1 == m_levels.size();
        if (m_params)
        {
            if (!pass->setUniformBuffer(BloomUpsampleParams::Slot, *m_params, zeroBorder ? m_borderOffset : 0))
                return false;
        }
        else
        {
            if (program != activeUp)
            {
                program->vec2Param("sceneSize") = Eigen::Vector2f(static_cast<float>(scene.width()),
                                                                static_cast<float>(scene.height()));
                activeUp = program;
            }
            program->floatParam("zeroBorder") = zeroBorder ? 1.0f : 0.0f;
        }
        if (!pass->setColorTexture(0, *m_levels[i], *m_sampler) || !pass->draw(m_quad) || !pass->end())
            return false;
    }
    return renderer.device().submit(encoder->finish());
}
