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
    m_baseOptions((convertToSRGB ? StaticShaderOptions::ConvertToSRGB : StaticShaderOptions::None) |
                  (preserveDepth ? StaticShaderOptions::PreserveDepth : StaticShaderOptions::None))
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

bool PassthroughViewportEffect::encode(Renderer& renderer, gpu::RenderPassEncoder& pass,
                                       const FramebufferObject& source, const FramebufferObject::Layout& destination)
{
    auto& device = renderer.device();
    auto* shader = renderer.getShaderManager().getShader(StaticShader::sRGB,
        StaticShaderOptions::Bloom | StaticShaderOptions::ConvertToSRGB);
    if (!shader || (!vo.created() && !celestia::engine::initializeFullscreenQuad(device, vo)))
        return false;
    if (!m_sampler)
        m_sampler = device.createSampler({ .wrapS = gpu::Sampler::AddressMode::EdgeClamp,
                                           .wrapT = gpu::Sampler::AddressMode::EdgeClamp,
                                           .mipFilter = gpu::Sampler::MipFilter::None });
    if (!m_params)
        m_params = device.createBuffer(gpu::Buffer::Type::Uniform, sizeof(DisplayParams), gpu::Buffer::Usage::Dynamic);
    const bool transparent = renderer.getTransparentBackground();
    if (!m_pipeline || m_pipeline->target != destination || m_pipeline->transparentBackground != transparent ||
        &m_pipeline->program != &shader->shaderProgram())
        m_pipeline = device.createRenderPipeline({ shader->shaderProgram(), vo.layout(), destination, {}, transparent });
    if (!m_sampler || !m_params || !m_pipeline)
        return false;

    const bool convert = util::is_set(m_baseOptions, StaticShaderOptions::ConvertToSRGB);
    const DisplayParams params{
        renderer.getToneMappingExposure(), convert && m_bloomSource ? renderer.getBloomStrength() : 0.f,
        convert ? static_cast<std::uint32_t>(renderer.getToneMappingMode()) : 0u,
        (transparent ? DisplayParams::Transparent : 0u) | (convert ? 0u : DisplayParams::SkipSRGB),
    };
    m_params->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
    // The display shader requires both bindings even when bloom strength is zero.
    return pass.setPipeline(*m_pipeline) && pass.setColorTexture(0, source, *m_sampler)
        && pass.setColorTexture(2, m_bloomSource ? *m_bloomSource : source, *m_sampler)
        && pass.setUniformBuffer(DisplayParams::Slot, *m_params) && pass.draw(vo);
}

bool PassthroughViewportEffect::render(Renderer* renderer, FramebufferObject* fbo, int width, int height)
{
    auto options = m_baseOptions;
    if (renderer->getTransparentBackground())
        options |= StaticShaderOptions::TransparentBackground;
    bool toneMap = util::is_set(options, StaticShaderOptions::ConvertToSRGB) &&
                   renderer->getToneMappingMode() != ToneMappingMode::None;
    if (toneMap)
    {
        options |= StaticShaderOptions::ToneMap;
        if (renderer->getToneMappingMode() == ToneMappingMode::ACES)
            options |= StaticShaderOptions::ToneMapACES;
        else if (renderer->getToneMappingMode() == ToneMappingMode::Reinhard)
            options |= StaticShaderOptions::ToneMapReinhard;
    }
    bool bloom = m_bloomSource != nullptr && util::is_set(options, StaticShaderOptions::ConvertToSRGB);
    if (bloom)
        options |= StaticShaderOptions::Bloom;
    auto *prog = renderer->getShaderManager().getShader(StaticShader::sRGB, options);
    bool multisampleDepth = util::is_set(options, StaticShaderOptions::MultisampleDepth);
    if (prog == nullptr && multisampleDepth)
    {
        // Older shader packs and drivers may need the resolved depth texture.
        auto dst = renderer->device().targets().current();
        if (!fbo->resolve(FramebufferObject::Attachment::Depth) || !dst.bind())
            return false;
        multisampleDepth = false;
        options &= ~StaticShaderOptions::MultisampleDepth;
        prog = renderer->getShaderManager().getShader(StaticShader::sRGB, options);
    }
    if (prog == nullptr)
        return false;

    if (!vo.created() && !celestia::engine::initializeFullscreenQuad(renderer->device(), vo))
        return false;

    prog->use();
    if (toneMap)
        prog->floatParam("exposure") = renderer->getToneMappingExposure();
    if (bloom)
    {
        prog->floatParam("bloomStrength") = renderer->getBloomStrength();
        m_bloomSource->bindColor(2);
    }
    bool preserveDepth = util::is_set(m_baseOptions, StaticShaderOptions::PreserveDepth);
    Renderer::PipelineState pipelineState;
    pipelineState.depthTest = preserveDepth;
    pipelineState.depthMask = preserveDepth;
    renderer->setPipelineState(pipelineState);
    if (multisampleDepth)
        fbo->bindMultisampleDepth(1);
    else if (preserveDepth)
        fbo->bindDepth(1);
    else
        gpu::TextureSlot(1).clear2D();
    fbo->bindColor(0);
    vo.draw();
    gpu::TextureSlot(0).clear2D();
    if (multisampleDepth)
        gpu::TextureSlot(1).clearMultisample();
    if (bloom)
        gpu::TextureSlot(2).clear2D();
    if (multisampleDepth || bloom)
        gpu::TextureSlot::restoreDefault();

    return true;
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
    vo.draw();
    gpu::TextureSlot(0).clear2D();

    return true;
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
