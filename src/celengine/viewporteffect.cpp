//
// viewporteffect.cpp
//
// Copyright © 2020 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "viewporteffect.h"

#include <span>

#include <celrender/rasterstate.h>

#include "bloom.h"
#include "framebuffer.h"
#include "render.h"

namespace gpu = celestia::gpu;
namespace util = celestia::util;

bool ViewportEffect::beginPass(Renderer* renderer, gpu::TargetBinding dst)
{
    Renderer::PipelineState pipelineState;
    pipelineState.depthMask = true;
    renderer->setPipelineState(pipelineState);
    return dst.beginPass({ .clear = gpu::Attachment::Color | gpu::Attachment::Depth,
                           .color = { 0.0f, 0.0f, 0.0f, renderer->getTransparentBackground() ? 0.0f : 1.0f } });
}

ViewportEffect::ViewportEffect(bool needsFloatSource, bool convertToSRGB, bool preserveDepth) :
    m_needsFloatSource(needsFloatSource),
    m_convertToSRGB(convertToSRGB),
    m_baseOptions(preserveDepth ? StaticShaderOptions::PreserveDepth : StaticShaderOptions::None)
{
}

void ViewportEffect::setPreserveDepth(bool enabled, bool multisample)
{
    util::set_or_unset(m_baseOptions, StaticShaderOptions::PreserveDepth, enabled);
    util::set_or_unset(m_baseOptions, StaticShaderOptions::MultisampleDepth, enabled && multisample);
}

FramebufferObject::Attachment ViewportEffect::sourceAttachments() const
{
    auto attachments = FramebufferObject::Attachment::Color;
    if (util::is_set(m_baseOptions, StaticShaderOptions::PreserveDepth)
        && !util::is_set(m_baseOptions, StaticShaderOptions::MultisampleDepth))
        attachments |= FramebufferObject::Attachment::Depth;
    return m_metering ? attachments | FramebufferObject::Attachment::Meter : attachments;
}

bool ViewportEffect::drawDisplay(Renderer& renderer, gpu::RenderPassEncoder& pass,
                                 const FramebufferObject& source, const FramebufferObject::Layout& destination,
                                 const CelestiaGLProgram& shader, StaticShaderOptions options, bool depthOnly)
{
    auto& device = renderer.device();
    if (!vo.created() && !celestia::engine::initializeFullscreenQuad(device, vo))
        return false;
    if (!m_sampler)
        m_sampler = device.createSampler({ .wrapS = gpu::Sampler::AddressMode::EdgeClamp,
                                           .wrapT = gpu::Sampler::AddressMode::EdgeClamp,
                                           .mipFilter = gpu::Sampler::MipFilter::None });
    const bool transparent = renderer.getTransparentBackground();
    const bool depth = util::is_set(options, StaticShaderOptions::PreserveDepth);
    auto& [pipeline, buffer, uploaded] = depthOnly ? m_restore : m_display;
    if (!pipeline || pipeline->target != destination || pipeline->transparentBackground != transparent ||
        &pipeline->program != &shader.shaderProgram())
    {
        const gpu::PipelineState state{ .depthTest = depth, .depthMask = depth };
        gpu::PipelineDescriptor desc{ shader.shaderProgram(), vo.layout(), destination, state, transparent };
        desc.overwriteDepth = depth;
        pipeline = device.createRenderPipeline(desc);
    }
    if (m_sampler && !m_sampler->isValid() && source.hasMeter())
        m_sampler.reset();
    if (!m_sampler || !pipeline)
        return false;

    const DisplayParams params{
        renderer.getToneMappingExposure(), m_convertToSRGB && m_bloomSource ? renderer.getBloomStrength() : 0.f,
        m_convertToSRGB ? static_cast<std::uint32_t>(renderer.getToneMappingMode()) : 0u,
        (transparent ? DisplayParams::Transparent : 0u) | (m_convertToSRGB ? 0u : DisplayParams::SkipSRGB) |
        (depthOnly ? DisplayParams::DepthOnly : 0u) |
        (m_convertToSRGB && !depthOnly && !transparent && renderer.getDithering() ? DisplayParams::Dither : 0u),
        1.0f / m_sceneLightScale,
    };
    if (!buffer || params != uploaded)
    {
        if (!buffer)
            buffer = device.createBuffer(gpu::Buffer::Type::Uniform, sizeof(DisplayParams), gpu::Buffer::Usage::Dynamic);
        if (!buffer)
            return false;
        buffer->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
        uploaded = params;
    }
    return pass.setPipeline(*pipeline) && pass.setColorTexture(0, source, *m_sampler)
        && (!depth || pass.setDepthTexture(source))
        && (!util::is_set(options, StaticShaderOptions::Bloom)
            || pass.setColorTexture(2, m_bloomSource ? *m_bloomSource : source, *m_sampler))
        && pass.setUniformBuffer(DisplayParams::Slot, *buffer) && pass.draw(vo);
}

bool ViewportEffect::encode(Renderer& renderer, gpu::RenderPassEncoder& pass,
                            const FramebufferObject& source, const FramebufferObject& destination)
{
    // The WGSL shader requires both color bindings even when bloom strength is zero.
    const auto options = m_baseOptions | StaticShaderOptions::Bloom;
    auto* shader = renderer.getShaderManager().getShader(StaticShader::sRGB, options);
    return shader && drawDisplay(renderer, pass, source, destination.layout(), *shader, options);
}

bool ViewportEffect::render(Renderer* renderer, FramebufferObject* fbo, int width, int height)
{
    return renderGL(*renderer, *fbo, false);
}

bool ViewportEffect::renderGL(Renderer& renderer, FramebufferObject& fbo, bool depthOnly)
{
    auto options = m_baseOptions;
    if (!depthOnly && m_convertToSRGB && renderer.getToneMappingMode() != ToneMappingMode::None)
        options |= StaticShaderOptions::ToneMap;
    if (!depthOnly && m_convertToSRGB && m_bloomSource)
        options |= StaticShaderOptions::Bloom;
    auto *prog = renderer.getShaderManager().getShader(StaticShader::sRGB, options);
    if (prog == nullptr && util::is_set(options, StaticShaderOptions::MultisampleDepth))
    {
        // Older shader packs and drivers may need the resolved depth texture.
        auto dst = renderer.device().targets().current();
        if (!fbo.resolve(FramebufferObject::Attachment::Depth) || !dst.bind())
            return false;
        options &= ~StaticShaderOptions::MultisampleDepth;
        prog = renderer.getShaderManager().getShader(StaticShader::sRGB, options);
    }
    if (prog == nullptr)
        return false;

    auto encoder = renderer.createCommandEncoder();
    auto* pass = encoder ? encoder->beginCurrentRenderPass() : nullptr;
    if (!pass)
        return false;

    // The caller owns the bound framebuffer; GL pipelines don't need its formats.
    const bool drawn = drawDisplay(renderer, *pass, fbo, {}, *prog, options, depthOnly);
    return pass->end() && drawn && renderer.device().submit(encoder->finish());
}

bool ViewportEffect::restoreDepth(Renderer& renderer, FramebufferObject& source)
{
    // GL annotations use the destination depth buffer to order overlapping labels.
    setPreserveDepth(true, source.hasMultisampleDepth());
    renderer.setPipelineState({ .depthMask = true });
    renderer.device().targets().clearAttachments(gpu::Attachment::Depth);
    const auto mask = gpu::colorMask();
    gpu::setColorMask({});
    const bool ok = renderGL(renderer, source, true);
    gpu::setColorMask(mask);
    return ok;
}
