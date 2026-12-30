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

#include <numbers>

#include <celengine/render.h>
#include <celmath/mathlib.h>

namespace celestia::render
{

namespace
{
constexpr float kEclipticScale = 1000.0f;
constexpr int kEclipticCount = 200;

constexpr float PI = std::numbers::pi_v<float>;
}

EclipticLineRenderer::EclipticLineRenderer(Renderer &renderer) :
    m_renderer(renderer),
    m_lineRenderer(renderer, LineRenderer::PrimType::LineStrip)
{
}

void
EclipticLineRenderer::init()
{
    m_initialized = true;
    for (int i = 0; i < kEclipticCount; i++)
    {
        float s, c;
        float angle = static_cast<float>(2 * i) / static_cast<float>(kEclipticCount) * PI;
        math::sincos(angle, s, c);
        m_lineRenderer.addVertex(c * kEclipticScale, 0.0f, s * kEclipticScale);
    }
    // Close the strip explicitly; WebGPU has no line-loop topology.
    m_lineRenderer.addVertex(kEclipticScale, 0.0f, 0.0f);
}

void
EclipticLineRenderer::render(gpu::RenderPassEncoder& pass)
{
    if (!m_initialized)
        init();

    if (m_lineRenderer.begin(pass, {&m_renderer.getProjectionMatrix(), &m_renderer.getModelViewMatrix()}))
        m_lineRenderer.draw(pass, m_renderer.colors.Ecliptic, kEclipticCount + 1);
}

} // namespace celestia::render
