// starfield.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "pointstarvertexbuffer.h"

#include <utility>

#include "texture.h"

namespace gpu = celestia::gpu;

PointStarVertexBuffer::PointStarVertexBuffer(Renderer &renderer, capacity_t capacity) :
    m_renderer(renderer),
    m_capacity(capacity),
    m_vertices(std::make_unique<StarVertex[]>(capacity))
{
}

void PointStarVertexBuffer::setTexture(Texture& texture, const gpu::SamplerState* sampler)
{
    m_texture = texture.getTile(0, 0, 0).texture;
    m_sampler = sampler;
}

void PointStarVertexBuffer::start(bool billboard, float pointScale)
{
    m_batch.start(billboard);
    m_pointScale = pointScale;
    auto options = billboard ? StaticShaderOptions::Billboard : StaticShaderOptions::None;
    m_prog = m_renderer.getShaderManager().getShader(StaticShader::Star, options);
}

void PointStarVertexBuffer::render()
{
    const int count = std::exchange(m_nStars, 0u);
    if (count == 0 || !m_prog || !m_texture)
        return;

    m_renderer.starPipelineOwner().setActive(this);
    std::array<int, 4> vp;
    m_renderer.getViewport(vp);
    const auto& model = m_renderer.getCurrentModelViewMatrix();
    const auto& projection = m_renderer.getCurrentProjectionMatrix();
    const auto& shaders = m_renderer.getShaderManager();
    const StarParams params{
        model, projection, projection * model,
        1.0f / vp[2], 1.0f / vp[3], m_pointScale, shaders.fisheyeEnabled() ? 1.0f : 0.0f,
        m_renderer.getEffectiveCameraExposure(), shaders.physicalLightScale(),
        m_renderer.starPipelineOwner().depthTest ? 0.0f : 1.0f,
    };
    auto configure = [&](auto add)
    {
        using P = CelestiaGLProgram;
        add(m_batch.billboard() ? P::CenterAttributeIndex : P::VertexCoordAttributeIndex, 3, offsetof(StarVertex, position));
        add(P::PointSizeAttributeIndex, 1, offsetof(StarVertex, size));
        add(P::ColorAttributeIndex, 4, offsetof(StarVertex, color), true);
    };
    m_batch.submit(m_renderer, *m_prog, params, m_vertices.get(), count, m_capacity, configure, m_texture, m_sampler);
}

void PointStarVertexBuffer::finish()
{
    render();
    m_renderer.starPipelineOwner().clearIfActive(this);
}
