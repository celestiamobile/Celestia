// referencemarkrenderer.cpp
//
// Copyright (C) 2007-2025, Celestia Development Team
//
// Based on axisarrow.cpp, planetgrid.cpp
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "referencemarkrenderer.h"

#include <numbers>

#include <Eigen/Core>

#include <celengine/glsupport.h>
#include <celengine/render.h>
#include <celengine/referencemarkgeometry.h>
#include <celengine/shadermanager.h>
#include <celmath/mathlib.h>
#include "gl/buffer.h"
#include "gl/vertexobject.h"

namespace celestia::render
{

namespace
{

constexpr unsigned int circleSubdivisions = 100U;

} // end unnamed namespace

ArrowRenderer::~ArrowRenderer() = default;

ArrowRenderer::ArrowRenderer(const Renderer& renderer) :
    m_lineRenderer(renderer)
{
    auto geometry = engine::referenceArrowGeometry();
    const auto& vertices = geometry.vertices;
    std::vector<GLushort> indices(geometry.indices.begin(), geometry.indices.end());

    auto m_buffer = gl::Buffer::create(gl::Buffer::TargetHint::Array, std::as_bytes(std::span{vertices}));

    m_vo.addVertexBuffer(m_buffer,
                         CelestiaGLProgram::VertexCoordAttributeIndex,
                         3,
                         gl::VertexObject::DataType::Float);
    auto indexBuffer = gl::Buffer::create(gl::Buffer::TargetHint::ElementArray, std::as_bytes(std::span{indices}));
    m_vo.setCount(static_cast<int>(indices.size()));
    m_vo.setIndexBuffer(indexBuffer, 0, gl::VertexObject::IndexType::UnsignedShort);

    ShaderProperties shaderProperties;
    shaderProperties.texUsage = TexUsage::VertexColors;
    shaderProperties.lightModel = LightingModel::UnlitModel;
    m_prog = renderer.getShaderManager().getShader(shaderProperties);
}

PlanetGridRenderer::PlanetGridRenderer(const Renderer& renderer) :
    m_latitudeRenderer(renderer, 1.0f, LineRenderer::PrimType::LineStrip, LineRenderer::StorageType::Static),
    m_equatorRenderer(renderer, 2.0f, LineRenderer::PrimType::LineStrip, LineRenderer::StorageType::Static),
    m_longitudeRenderer(renderer, 1.0f, LineRenderer::PrimType::LineStrip, LineRenderer::StorageType::Static)
{
    for (unsigned int i = 0; i <= circleSubdivisions + 1; i++)
    {
        float s, c;
        math::sincos((2.0f * std::numbers::pi_v<float>) * static_cast<float>(i) / circleSubdivisions, s, c);
        Eigen::Vector3f latitudePoint(c, 0.0f, s);
        Eigen::Vector3f longitudePoint(c, s, 0.0f);
        m_latitudeRenderer.addVertex(latitudePoint);
        m_equatorRenderer.addVertex(latitudePoint);
        m_longitudeRenderer.addVertex(longitudePoint);
    }
}

ReferenceMarkRenderer::ReferenceMarkRenderer(Renderer& renderer) :
    m_renderer(renderer)
{
}

ArrowRenderer&
ReferenceMarkRenderer::arrowRenderer()
{
    if (!m_arrowRenderer)
        m_arrowRenderer = std::make_unique<ArrowRenderer>(m_renderer);
    return *m_arrowRenderer;
}

PlanetGridRenderer&
ReferenceMarkRenderer::planetGridRenderer()
{
    if (!m_planetGridRenderer)
        m_planetGridRenderer = std::make_unique<PlanetGridRenderer>(m_renderer);
    return *m_planetGridRenderer;
}

LineRenderer&
ReferenceMarkRenderer::visibleRegionRenderer()
{
    if (!m_visibleRegionRenderer)
        m_visibleRegionRenderer = std::make_unique<LineRenderer>(m_renderer, 1.0f, render::LineRenderer::PrimType::LineStrip);
    return *m_visibleRegionRenderer;
}

} // end namespace celestia::render
