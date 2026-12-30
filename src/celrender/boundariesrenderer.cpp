// boundariesrenderer.cpp
//
// Copyright (C) 2018-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "boundariesrenderer.h"

#include <numeric>

#include <celengine/boundaries.h>

namespace celestia::render
{

BoundariesRenderer::BoundariesRenderer(const Renderer &renderer, const ConstellationBoundaries *boundaries) :
    m_lineRenderer(renderer),
    m_boundaries(boundaries)
{
}

bool BoundariesRenderer::sameBoundaries(const ConstellationBoundaries *boundaries) const
{
    return m_boundaries == boundaries;
}

void BoundariesRenderer::render(const Color &color, const Matrices &mvp, gpu::RenderPassEncoder& pass)
{
    if (!m_initialized)
    {
        if (!prepare()) return;
        m_initialized = true;
    }

    if (m_lineRenderer.begin(pass, mvp))
        m_lineRenderer.draw(pass, color, m_lineCount * 2);
}


bool BoundariesRenderer::prepare()
{
    const auto& chains = m_boundaries->getChains();
    auto lineCount = std::accumulate(chains.begin(), chains.end(), 0,
                                     [](int a, const auto& b) { return a + static_cast<int>(b.size()) - 1; });

    if (lineCount == 0)
        return false;

    m_lineCount = lineCount;

    for (const auto& chain : chains)
    {
        for (ConstellationBoundaries::Chain::size_type i = 1; i < chain.size(); i++)
            m_lineRenderer.addSegment(chain[i - 1], chain[i]);
    }

    return true;
}

} // namespace celestia::render
