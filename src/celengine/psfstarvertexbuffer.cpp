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
#include <cmath>
#include <numbers>
#include <span>

#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
#include <celrender/vertexobject.h>
#include <celrender/psfpointlargerenderer.h>
#include <celastro/astro.h>
#include <celutil/color.h>

#include "render.h"
#include "shadermanager.h"
#include "starpipelineowner.h"

namespace util = celestia::util;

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

PsfStarVertexBuffer::PsfStarVertexBuffer(const Renderer &renderer,
                                         capacity_t capacity) :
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
    m_useLargePoints = mode == Mode::Point
                      && 2.0f * m_pointRadius * m_pointScale > static_cast<float>(gpu::maxPointSize());
    if (m_useLargePoints)
    {
        if (m_largePointRenderer == nullptr)
            m_largePointRenderer = std::make_unique<PsfPointLargeRenderer>(m_renderer, m_capacity);
        m_largePointRenderer->setPointRadius(m_pointRadius);
        m_largePointRenderer->setPointScale(m_pointScale);
        m_largePointRenderer->start();
        return;
    }

    StaticShader id = (mode == Mode::Point) ? StaticShader::PsfStarPoint
                                            : StaticShader::PsfStarGlow;
    m_prog = m_renderer.getShaderManager().getShader(id);
}

void
PsfStarVertexBuffer::render()
{
    if (m_useLargePoints)
    {
        m_largePointRenderer->render();
        return;
    }

    if (m_nStars == 0 || m_prog == nullptr)
        return;

    makeCurrent();

    m_bo->setData(std::as_bytes(std::span(m_vertices.get(), m_nStars)), gpu::Buffer::Usage::Stream);

    // makeCurrent() may flush another buffer, so enable only after it returns.
    gpu::setProgramPointSize(true);
    m_vo->draw(m_nStars);
    gpu::setProgramPointSize(false);
    m_nStars = 0;
}

void
PsfStarVertexBuffer::makeCurrent()
{
    auto &owner = m_renderer.starPipelineOwner();
    if (m_prog == nullptr)
        return;

    owner.setActive(this);  // flushes whoever held the pipeline before

    setupVertexArrayObject();

    m_prog->use();
    m_prog->setMVPMatrices(m_renderer.getCurrentProjectionMatrix(),
                           m_renderer.getCurrentModelViewMatrix());
    m_prog->floatParam("pointRadius") = m_pointRadius;
    m_prog->floatParam("pointScale")  = m_pointScale;
    if (m_mode == Mode::Glow)
    {
        float a = (m_pointRadius > 0.0f) ? (m_optimization / m_pointRadius) : 0.0f;
        float denom = (std::numbers::pi_v<float> / std::max(m_pointRadius, 1e-6f)) - a;
        float b = (denom != 0.0f) ? (1.0f / denom) : 0.0f;
        m_prog->floatParam("psfA") = a;
        m_prog->floatParam("psfB") = b;
        m_prog->floatParam("psfMinVisRad") = gpu::sRGBRendering()
                                                 ? celestia::astro::LOWEST_IRRADIATION_SRGB
                                                 : celestia::astro::LOWEST_IRRADIATION;
    }
}

void
PsfStarVertexBuffer::setupVertexArrayObject()
{
    if (m_initialized)
        return;

    m_initialized = true;

    m_bo = m_renderer.device().createBuffer(gpu::Buffer::Type::Vertex,
                                            sizeof(StarVertex) * m_capacity,
                                            gpu::Buffer::Usage::Stream);
    m_vo = std::make_unique<gpu::VertexObject>(m_renderer.device().createVertexObject(gpu::VertexObject::Primitive::Points));

    m_vo->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, position));

    // Both peaks share one attribute; glow shaders consume only the first.
    m_vo->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::IntensityAttributeIndex,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, radiance));

    // continuous distance-derived glow fade; float for a smooth transition
    m_vo->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::AlphaAttributeIndex,
        1,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, alpha));

    m_vo->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::LimbRadiusAttributeIndex,
        1,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, limbRadius));

    m_vo->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::ColorAttributeIndex,
        3,
        gpu::VertexObject::DataType::UnsignedByte,
        true,
        sizeof(StarVertex),
        offsetof(StarVertex, color));
}

void
PsfStarVertexBuffer::finish()
{
    if (m_useLargePoints)
    {
        m_largePointRenderer->finish();
        return;
    }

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
    if (m_useLargePoints)
    {
        m_largePointRenderer->addStar(pos, color, radiance, limbRadius, alpha);
        return;
    }

    assert(m_nStars < m_capacity);
    m_vertices[m_nStars].position = pos;
    m_vertices[m_nStars].radiance = radiance;
    m_vertices[m_nStars].limbRadius = limbRadius;
    m_vertices[m_nStars].alpha = alpha;
    color.get(m_vertices[m_nStars].color);
    ++m_nStars;

    if (m_nStars == m_capacity)
    {
        render();
        m_nStars = 0;
    }
}
} // namespace celestia::render
