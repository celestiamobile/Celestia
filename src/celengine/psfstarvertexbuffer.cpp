// psfstarvertexbuffer.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "psfstarvertexbuffer.h"

#include <cassert>
#include <numbers>
#include <utility>

#include <celrender/capabilities.h>
#include <celastro/astro.h>
#include <celutil/color.h>

#include "render.h"
#include "shadermanager.h"
#include "starpipelineowner.h"

namespace celestia::render
{

Color
psfGreenNormalization(const Color &c, float saturationLimit, float &greenScale,
                      bool referenceEmission)
{
    if (referenceEmission)
    {
        greenScale = 1.0f;
        return c;
    }

    float r = c.red();
    float g = c.green();
    float b = c.blue();

    float mx = std::max({ r, g, b });
    if (mx <= 0.0f)
    {
        greenScale = 1.0f;
        return c;
    }

    r /= mx;
    g /= mx;
    b /= mx;

    float mn = std::min({ r, g, b });
    if (float delta = saturationLimit - mn; delta > 0.0f)
    {
        // Desaturate toward white so no channel falls below the limit.
        float dr = 1.0f - r;
        float dg = 1.0f - g;
        float db = 1.0f - b;
        r = std::min(1.0f, r + delta * dr * dr);
        g = std::min(1.0f, g + delta * dg * dg);
        b = std::min(1.0f, b + delta * db * db);
    }

    greenScale = (g > 0.0f) ? (1.0f / g) : 1.0f;
    return Color(r, g, b);
}

PsfStarVertexBuffer::PsfStarVertexBuffer(Renderer &renderer, capacity_t capacity) :
    m_renderer(renderer),
    m_capacity(capacity),
    m_vertices(std::make_unique<StarVertex[]>(capacity))
{
}

PsfStarVertexBuffer::~PsfStarVertexBuffer() = default;

void
PsfStarVertexBuffer::start(Mode mode)
{
    m_mode = mode;
    const bool billboard = m_renderer.starPipelineOwner().pass || mode == Mode::LargeGlow ||
        (mode == Mode::Point && 2.0f * m_pointRadius * m_pointScale > gpu::maxPointSize());
    m_batch.start(billboard);
    auto id = mode == Mode::Point ? StaticShader::PsfStarPoint : StaticShader::PsfStarGlow;
    m_prog = m_renderer.getShaderManager().getShader(id, billboard ? StaticShaderOptions::Billboard
                                                                  : StaticShaderOptions::None);
}

void
PsfStarVertexBuffer::render()
{
    const int count = std::exchange(m_nStars, 0u);
    if (count == 0 || !m_prog)
        return;

    m_renderer.starPipelineOwner().setActive(this);

    std::array<int, 4> vp;
    m_renderer.getViewport(vp);
    const auto& model = m_renderer.getCurrentModelViewMatrix();
    const auto& projection = m_renderer.getCurrentProjectionMatrix();
    const auto& shaders = m_renderer.getShaderManager();
    const float a = m_pointRadius > 0.0f ? m_optimization / m_pointRadius : 0.0f;
    const float denom = std::numbers::pi_v<float> / std::max(m_pointRadius, 1e-6f) - a;
    const PsfStarParams params{
        model, projection, projection * model,
        1.0f / vp[2], 1.0f / vp[3], m_pointRadius, m_pointScale,
        a, denom != 0.0f ? 1.0f / denom : 0.0f,
        gpu::sRGBRendering() ? astro::LOWEST_IRRADIATION_SRGB : astro::LOWEST_IRRADIATION,
        shaders.physicalLightScale(), m_mode == Mode::Point ? 0.0f : 1.0f, shaders.fisheyeEnabled() ? 1.0f : 0.0f,
    };
    auto configure = [&](auto add)
    {
        using P = CelestiaGLProgram;
        add(m_batch.billboard() ? P::CenterAttributeIndex : P::VertexCoordAttributeIndex, 3, offsetof(StarVertex, position));
        add(P::IntensityAttributeIndex, 2, offsetof(StarVertex, radiance));
        add(P::LimbRadiusAttributeIndex, 2, offsetof(StarVertex, limbRadius));
        add(P::ColorAttributeIndex, 4, offsetof(StarVertex, color), true);
    };
    m_batch.submit(m_renderer, *m_prog, params, m_vertices.get(), count, m_capacity, configure);
}

void
PsfStarVertexBuffer::finish()
{
    render();
    m_renderer.starPipelineOwner().clearIfActive(this);
}

void
PsfStarVertexBuffer::addStar(const Eigen::Vector3f &pos,
                             const Color &color,
                             float peakRadiance,
                             float limbRadius,
                             float alpha)
{
    addStar(pos, color, Eigen::Vector2f(peakRadiance, 0.0f), limbRadius, alpha);
}

void
PsfStarVertexBuffer::addStar(const Eigen::Vector3f &pos,
                             const Color &color,
                             const Eigen::Vector2f &radiance,
                             float limbRadius,
                             float alpha)
{
    assert(m_nStars < m_capacity);
    m_vertices[m_nStars].position = pos;
    m_vertices[m_nStars].radiance = radiance;
    m_vertices[m_nStars].limbRadius = limbRadius;
    m_vertices[m_nStars].alpha = alpha;
    color.get(m_vertices[m_nStars].color);
    ++m_nStars;

    if (m_nStars == m_capacity)
        render();
}

} // namespace celestia::render
