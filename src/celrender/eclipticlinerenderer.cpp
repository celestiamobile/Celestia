// eclipticlinerenderer.cpp
//
// Copyright (C) 2001-present, Celestia Development Team
// Original version Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "eclipticlinerenderer.h"

#include <celengine/render.h>
#include "skygriddata.h"

namespace celestia::render
{

namespace
{
constexpr int kEclipticCount = 200;
}

EclipticLineRenderer::EclipticLineRenderer(Renderer &renderer) :
    m_renderer(renderer),
    m_lineRenderer(renderer, 1.0f, LineRenderer::PrimType::LineLoop, LineRenderer::StorageType::Static)
{
}

void
EclipticLineRenderer::init()
{
    m_initialized = true;
    for (const auto& point : buildEclipticLine())
        m_lineRenderer.addVertex(point.x(), point.y(), point.z());
}

void
EclipticLineRenderer::render()
{
    if (!m_initialized)
        init();

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = {GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA};
    ps.smoothLines = true;
    m_renderer.setPipelineState(ps);

    m_lineRenderer.render({&m_renderer.getProjectionMatrix(), &m_renderer.getModelViewMatrix()}, m_renderer.colors.Ecliptic, kEclipticCount);
    m_lineRenderer.finish();
}

} // namespace celestia::render
