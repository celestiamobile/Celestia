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
#include "warpmesh.h"

namespace gpu = celestia::gpu;
namespace util = celestia::util;

static const Renderer::PipelineState ps;

bool ViewportEffect::beginPass(Renderer* renderer, gpu::TargetBinding dst)
{
    Renderer::PipelineState pipelineState;
    pipelineState.depthMask = true;
    renderer->setPipelineState(pipelineState);
    return dst.beginPass({ .clear = gpu::Attachment::Color | gpu::Attachment::Depth,
                           .color = { 0.0f, 0.0f, 0.0f, renderer->getTransparentBackground() ? 0.0f : 1.0f } });
}

bool ViewportEffect::distortXY(float &x, float &y)
{
    return true;
}

PassthroughViewportEffect::PassthroughViewportEffect(bool needsFloatSource, bool convertToSRGB,
                                                   bool preserveDepth) :
    m_needsFloatSource(needsFloatSource),
    m_convertToSRGB(convertToSRGB),
    m_baseOptions(preserveDepth ? StaticShaderOptions::PreserveDepth : StaticShaderOptions::None)
{
}

void PassthroughViewportEffect::setPreserveDepth(bool enabled, bool multisample)
{
    util::set_or_unset(m_baseOptions, StaticShaderOptions::PreserveDepth, enabled);
    util::set_or_unset(m_baseOptions, StaticShaderOptions::MultisampleDepth, enabled && multisample);
}

FramebufferObject::Attachment PassthroughViewportEffect::sourceAttachments() const
{
    auto attachments = FramebufferObject::Attachment::Color;
    if (util::is_set(m_baseOptions, StaticShaderOptions::PreserveDepth)
        && !util::is_set(m_baseOptions, StaticShaderOptions::MultisampleDepth))
        attachments |= FramebufferObject::Attachment::Depth;
    return m_metering ? attachments | FramebufferObject::Attachment::Meter : attachments;
}

bool PassthroughViewportEffect::drawDisplay(Renderer& renderer, gpu::RenderPassEncoder& pass,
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
        (depthOnly ? DisplayParams::DepthOnly : 0u),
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

bool PassthroughViewportEffect::encode(Renderer& renderer, gpu::RenderPassEncoder& pass,
                                       const FramebufferObject& source, const FramebufferObject& destination)
{
    // The WGSL shader requires both color bindings even when bloom strength is zero.
    const auto options = m_baseOptions | StaticShaderOptions::Bloom;
    auto* shader = renderer.getShaderManager().getShader(StaticShader::sRGB, options);
    return shader && drawDisplay(renderer, pass, source, destination.layout(), *shader, options);
}

bool PassthroughViewportEffect::render(Renderer* renderer, FramebufferObject* fbo, int width, int height)
{
    return renderGL(*renderer, *fbo, false);
}

bool PassthroughViewportEffect::renderGL(Renderer& renderer, FramebufferObject& fbo, bool depthOnly)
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

bool PassthroughViewportEffect::restoreDepth(Renderer& renderer, FramebufferObject& source)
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

WarpMeshViewportEffect::WarpMeshViewportEffect(std::unique_ptr<WarpMesh>&& _mesh) :
    mesh(std::move(_mesh))
{
}

WarpMeshViewportEffect::~WarpMeshViewportEffect() = default;

bool WarpMeshViewportEffect::beginPass(Renderer* renderer, gpu::TargetBinding dst)
{
    if (mesh == nullptr)
        return false;

    return ViewportEffect::beginPass(renderer, dst);
}

bool WarpMeshViewportEffect::render(Renderer* renderer, FramebufferObject* fbo, int width, int height)
{
    auto *prog = renderer->getShaderManager().getShader(StaticShader::WarpMesh);
    if (prog == nullptr)
        return false;

    initialize(renderer->device());

    prog->use();
    prog->floatParam("screenRatio") = (float)height / width;
    fbo->bindColor(0);
    renderer->setPipelineState(ps);
    const bool drawn = gpu::ImmediatePass(renderer->device()).draw(vo);
    gpu::TextureSlot(0).clear2D();

    return drawn;
}

bool WarpMeshViewportEffect::encode(Renderer& renderer, gpu::RenderPassEncoder& pass,
                                    const FramebufferObject& source, const FramebufferObject& destination)
{
    auto& device = renderer.device();
    initialize(device);
    const auto layout = destination.layout();
    const bool transparent = renderer.getTransparentBackground();
    auto bind = [&](auto& pipeline, const auto& vertices, StaticShaderOptions options)
    {
        if (!pipeline || pipeline->target != layout || pipeline->transparentBackground != transparent)
        {
            auto* shader = renderer.getShaderManager().getShader(StaticShader::WarpMesh, options);
            if (!shader)
                return false;
            pipeline = device.createRenderPipeline({ shader->shaderProgram(), vertices.layout(), layout, ps, transparent });
        }
        return pipeline && pass.setPipeline(*pipeline);
    };
    // A load clear would erase the other views. Clear only this view's scissor.
    if (source.width() != destination.width() || source.height() != destination.height())
    {
        if (!m_clearQuad.created() && !celestia::engine::initializeFullscreenQuad(device, m_clearQuad))
            return false;
        auto options = transparent ? StaticShaderOptions::ClearTransparent : StaticShaderOptions::ClearOpaque;
        if (!bind(m_clearPipeline, m_clearQuad, options) || !pass.draw(m_clearQuad))
            return false;
    }
    if (!m_sampler)
        m_sampler = device.createSampler({ .wrapS = gpu::Sampler::AddressMode::EdgeClamp,
                                           .wrapT = gpu::Sampler::AddressMode::EdgeClamp,
                                           .mipFilter = gpu::Sampler::MipFilter::None });
    return m_sampler && bind(m_pipeline, vo, StaticShaderOptions::None) &&
           pass.setColorTexture(0, source, *m_sampler) && pass.draw(vo);
}

void WarpMeshViewportEffect::initialize(gpu::Device& device)
{
    if (initialized)
        return;
    initialized = true;

    vo = device.createVertexObject(gpu::VertexObject::Primitive::Triangles);
    mesh->setUpVertexObject(device, vo);
}

bool WarpMeshViewportEffect::distortXY(float &x, float &y)
{
    if (mesh == nullptr)
        return false;

    float u;
    float v;
    if (!mesh->mapVertex(x * 2.0f, y * 2.0f, u, v))
        return false;

    x = u / 2.0f;
    y = v / 2.0f;
    return true;
}
