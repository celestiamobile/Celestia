// skygridrenderer.cpp
//
// Celestial longitude/latitude grid renderer.
//
// Extracted from skygrid.cpp
// Copyright (C) 2008-present, the Celestia Development Team
// Initial version by Chris Laurel, <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "skygridrenderer.h"
#include "skygriddata.h"

#include <celengine/render.h>
#include <celengine/skygrid.h>
#include <celmath/vecgl.h>

namespace celestia::render
{

SkyGridRenderer::SkyGridRenderer(Renderer& renderer) :
    m_gridRenderer(renderer, 1.0f, LineRenderer::PrimType::LineStrip, LineRenderer::StorageType::Stream),
    m_crossRenderer(renderer, 1.0f, LineRenderer::PrimType::Lines, LineRenderer::StorageType::Stream),
    m_renderer(renderer)
{
}

SkyGridRenderer::~SkyGridRenderer() = default;

void
SkyGridRenderer::render(const engine::SkyGrid& grid, float zoom)
{
    auto geometry = buildSkyGridGeometry(m_renderer.getProjectionMode()->getFOV(zoom),
        m_renderer.getAspectRatio(), m_renderer.getCameraOrientation(), grid);
    for (const auto& label : geometry.labels)
        m_renderer.addBackgroundAnnotation(nullptr, label.text, grid.labelColor, label.position,
                                           label.horizontal, label.vertical);
    m_gridRenderer.startUpdate();
    for (const auto& vertex : geometry.arcs)
        m_gridRenderer.addVertex(vertex.x(), vertex.y(), vertex.z());
    Eigen::Matrix4f m = m_renderer.getModelViewMatrix() * math::rotate(geometry.worldFromGrid) * math::scale(1000.0f);
    Matrices matrices = { &m_renderer.getProjectionMatrix(), &m };
    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };
    ps.smoothLines = true;
    m_renderer.setPipelineState(ps);
    constexpr int arcSize = SkyGridGeometry::ArcSubdivisions + 1;
    for (std::size_t offset = 0; offset < geometry.arcs.size(); offset += arcSize)
        m_gridRenderer.render(matrices, grid.lineColor, arcSize, static_cast<int>(offset));
    m_crossRenderer.startUpdate();
    for (const auto& vertex : geometry.crosses)
        m_crossRenderer.addVertex(vertex.x(), vertex.y(), vertex.z());
    m_crossRenderer.render(matrices, grid.lineColor, 8);
    m_gridRenderer.clear();
    m_crossRenderer.clear();
    m_gridRenderer.finish();
    m_crossRenderer.finish();
}

} // namespace celestia::render
