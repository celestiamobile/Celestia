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

#include <array>
#include <span>

#include "framebuffer.h"
#include "render.h"
#include "warpmesh.h"

namespace gpu = celestia::gpu;
namespace util = celestia::util;

static const Renderer::PipelineState ps;

bool ViewportEffect::preprocess(Renderer* renderer, FramebufferObject* fbo)
{
    return fbo->bind();
}

bool ViewportEffect::prerender(Renderer* renderer, FramebufferObject* fbo, celestia::gpu::TargetBinding dst)
{
    auto attachments = sourceAttachments();
    // The MSAA scene already discarded unused depth/stencil before entering the effect chain.
    if (!fbo->isMultisample())
    {
        constexpr auto allAttachments =
            FramebufferObject::Attachment::Color | FramebufferObject::Attachment::Depth;
        fbo->discard(allAttachments & ~attachments);
    }

    // For renderbuffer MSAA (desktop GL / GLES3), blit the MSAA color buffer into
    // the resolve texture before switching to the destination framebuffer
    if (!fbo->resolve(attachments))
        return false;

    if (!dst.bind())
        return false;

    Renderer::PipelineState pipelineState;
    pipelineState.depthMask = true;
    renderer->setPipelineState(pipelineState);
    glClearColor(0.0f, 0.0f, 0.0f, renderer->getTransparentBackground() ? 0.0f : 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return true;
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
        auto dst = celestia::gpu::TargetBinding::current();
        if (!fbo->resolve(FramebufferObject::Attachment::Depth) || !dst.bind())
            return false;
        multisampleDepth = false;
        options &= ~StaticShaderOptions::MultisampleDepth;
        prog = renderer->getShaderManager().getShader(StaticShader::sRGB, options);
    }
    if (prog == nullptr)
        return false;

    initialize();

    prog->use();
    if (toneMap)
        prog->floatParam("exposure") = renderer->getToneMappingExposure();
    if (bloom)
    {
        prog->samplerParam("bloomTex") = 2;
        prog->floatParam("bloomStrength") = renderer->getBloomStrength();
        glActiveTexture(GL_TEXTURE2);
        m_bloomSource->bindColor();
    }
    bool preserveDepth = util::is_set(m_baseOptions, StaticShaderOptions::PreserveDepth);
    Renderer::PipelineState pipelineState;
    pipelineState.depthTest = preserveDepth;
    pipelineState.depthMask = preserveDepth;
    renderer->setPipelineState(pipelineState);
    prog->samplerParam("tex") = 0;
    prog->samplerParam("depthTex") = 1;
    glActiveTexture(GL_TEXTURE1);
    if (multisampleDepth)
        fbo->bindMultisampleDepth();
    else if (preserveDepth)
        fbo->bindDepth();
    else
        glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    fbo->bindColor();
    vo.draw();
    glBindTexture(GL_TEXTURE_2D, 0);
    if (multisampleDepth)
    {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
        glActiveTexture(GL_TEXTURE0);
    }
    if (bloom)
    {
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
    }

    return true;
}

void PassthroughViewportEffect::initialize()
{
    if (initialized)
        return;
    initialized = true;

    static constexpr std::array quadVertices = {
        // positions   // texCoords
        -1.0f,  1.0f,  0.0f, 1.0f,
        -1.0f, -1.0f,  0.0f, 0.0f,
         1.0f, -1.0f,  1.0f, 0.0f,

        -1.0f,  1.0f,  0.0f, 1.0f,
         1.0f, -1.0f,  1.0f, 0.0f,
         1.0f,  1.0f,  1.0f, 1.0f
    };

    vo = gpu::VertexObject(gpu::VertexObject::Primitive::Triangles);
    auto bo = gpu::Buffer::create(gpu::Buffer::Type::Vertex,
                                 std::as_bytes(std::span{quadVertices}),
                                 gpu::Buffer::Usage::Static);

    vo.setCount(6);
    vo.addVertexBuffer(
        bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        4 * sizeof(float),
        0);
    vo.addVertexBuffer(
        bo,
        CelestiaGLProgram::TextureCoord0AttributeIndex,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        4 * sizeof(float),
        2 * sizeof(float));
}

WarpMeshViewportEffect::WarpMeshViewportEffect(std::unique_ptr<WarpMesh>&& _mesh) :
    mesh(std::move(_mesh))
{
}

WarpMeshViewportEffect::~WarpMeshViewportEffect() = default;

bool WarpMeshViewportEffect::prerender(Renderer* renderer, FramebufferObject* fbo, celestia::gpu::TargetBinding dst)
{
    if (mesh == nullptr)
        return false;

    return ViewportEffect::prerender(renderer, fbo, dst);
}

bool WarpMeshViewportEffect::render(Renderer* renderer, FramebufferObject* fbo, int width, int height)
{
    auto *prog = renderer->getShaderManager().getShader(StaticShader::WarpMesh);
    if (prog == nullptr)
        return false;

    initialize();

    prog->use();
    prog->samplerParam("tex") = 0;
    prog->floatParam("screenRatio") = (float)height / width;
    fbo->bindColor();
    renderer->setPipelineState(ps);
    vo.draw();
    glBindTexture(GL_TEXTURE_2D, 0);

    return true;
}

void WarpMeshViewportEffect::initialize()
{
    if (initialized)
        return;
    initialized = true;

    vo = gpu::VertexObject(gpu::VertexObject::Primitive::Triangles);
    mesh->setUpVertexObject(vo);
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
