// cometrenderer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "cometrenderer.h"

#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/glsupport.h>
#include <celengine/observer.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celmath/mathlib.h>
#include <celmath/vecgl.h>
#include <celutil/indexlist.h>

using celestia::util::IndexListCapacity;

namespace celestia::render
{

namespace
{
constexpr int MaxCometTailPoints = CometTailGeometry::MaxPoints;
constexpr int MaxCometTailSlices = CometTailGeometry::MaxSlices;
constexpr int MaxVertices = MaxCometTailPoints*MaxCometTailSlices;
constexpr int MaxIndices = IndexListCapacity(MaxCometTailSlices, MaxCometTailPoints);

} // end unnamed namespace

CometRenderer::CometRenderer(Renderer &renderer) :
    m_renderer(renderer)
{
}

CometRenderer::~CometRenderer() = default;

bool
CometRenderer::initGL()
{
    if (m_initialized)
        return true;

    m_prog = m_renderer.getShaderManager().getShader(StaticShader::Comet);
    if (m_prog == nullptr)
        return false;

    m_brightnessLoc = m_prog->attribIndex("in_Brightness");

    m_vo = gl::VertexObject(gl::VertexObject::Primitive::TriangleStrip);
    m_bo = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                              static_cast<GLsizeiptr>(sizeof(CometTailVertex) * MaxVertices),
                              gl::Buffer::BufferUsage::StreamDraw);
    m_ibo = gl::Buffer::create(gl::Buffer::TargetHint::ElementArray,
                               static_cast<GLsizeiptr>(sizeof(GLushort) * MaxIndices),
                               gl::Buffer::BufferUsage::StreamDraw);

    m_vo
        .addVertexBuffer(
            m_bo,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            3,
            gl::VertexObject::DataType::Float,
            false,
            sizeof(CometTailVertex),
            offsetof(CometTailVertex, point))
        .addVertexBuffer(
            m_bo,
            CelestiaGLProgram::NormalAttributeIndex,
            3,
            gl::VertexObject::DataType::Float,
            false,
            sizeof(CometTailVertex),
            offsetof(CometTailVertex, normal))
        .addVertexBuffer(
            m_bo,
            m_brightnessLoc,
            1,
            gl::VertexObject::DataType::Float,
            false,
            sizeof(CometTailVertex),
            offsetof(CometTailVertex, brightness))
        .setIndexBuffer(m_ibo, 0, gl::VertexObject::IndexType::UnsignedShort);

    m_initialized = true;
    return true;
}

void
CometRenderer::render(const Body &body,
                      const Observer &observer,
                      const Eigen::Vector3f &pos,
                      float dustTailLength,
                      float discSizeInPixels,
                      const Matrices &m)
{
    if (m_prog == nullptr)
        return;

    double now = observer.getTime();

    float irradiance_max = 0.0f;
    // Find the sun with the largest irrradiance of light onto the comet
    // as function of the comet's position;
    // irradiance = sun's luminosity / square(distanceFromSun);
    Eigen::Vector3d sunPos(Eigen::Vector3d::Zero());
    for (const auto star : m_renderer.getNearStars())
    {
        if (star->getVisibility())
        {
            Eigen::Vector3d p = star->getPosition(now).offsetFromKm(observer.getPosition());
            float distanceFromSun = static_cast<float>((pos.cast<double>() - p).norm());
            float irradiance = star->getBolometricLuminosity() / math::square(distanceFromSun);

            if (irradiance > irradiance_max)
            {
                irradiance_max = irradiance;
                sunPos = p;
            }
        }
    }

    // direction to sun with dominant light irradiance:
    Eigen::Vector3f sunDir = (pos.cast<double>() - sunPos).cast<float>().normalized();
    m_geometry.compute(sunDir, body.getRadius(), dustTailLength, discSizeInPixels);
    float fadeFactor = cometTailFade(irradiance_max);

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = {GL_SRC_ALPHA, GL_ONE};
    ps.depthTest = true;
    m_renderer.setPipelineState(ps);

    m_prog->use();
    m_prog->setMVPMatrices(*m.projection, (*m.modelview) * math::translate(pos));
    m_prog->vec3Param("color") = GetBodyFeaturesManager()->getCometTailColor(&body).toVector3();
    m_prog->vec3Param("viewDir") = pos.normalized();
    m_prog->floatParam("fadeFactor") = fadeFactor;

    m_bo->invalidateData().setSubData(0, std::as_bytes(std::span(m_geometry.vertices)));
    m_ibo->invalidateData().setSubData(0, std::as_bytes(std::span(m_geometry.indices)));

    glDisable(GL_CULL_FACE);
    int count = static_cast<int>(m_geometry.indices.size());
    m_vo.draw(count);
    glEnable(GL_CULL_FACE);
}

} // namespace celestia::render
