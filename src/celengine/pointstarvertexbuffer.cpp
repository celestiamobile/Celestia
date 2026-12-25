// starfield.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <celrender/rasterstate.h>
#include <celrender/vertexobject.h>
#include <celutil/color.h>
#include "objectrenderer.h"
#include "shadermanager.h"
#include "render.h"
#include "texture.h"
#include "pointstarvertexbuffer.h"
#include "starpipelineowner.h"

namespace gpu = celestia::gpu;
namespace util = celestia::util;

PointStarVertexBuffer::PointStarVertexBuffer(const Renderer &renderer,
                                             capacity_t capacity) :
    m_renderer(renderer),
    m_capacity(capacity),
    m_vertices(std::make_unique<StarVertex[]>(capacity))
{
}

void PointStarVertexBuffer::startSprites()
{
    m_prog = m_renderer.getShaderManager().getShader(StaticShader::Star);
    m_pointSizeFromVertex = true;
}

void PointStarVertexBuffer::startBasicPoints()
{
    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::VertexColors | TexUsage::StaticPointSize;
    shadprop.lightModel = LightingModel::UnlitModel;
    m_prog = m_renderer.getShaderManager().getShader(shadprop);
    m_pointSizeFromVertex = false;
}

void PointStarVertexBuffer::render()
{
    if (m_nStars == 0 || m_prog == nullptr)
        return;

    makeCurrent();

    if (m_texture != nullptr)
        m_texture->bind();

    m_bo->setData(std::as_bytes(std::span(m_vertices.get(), m_nStars)), gpu::Buffer::Usage::Stream);

    gpu::setProgramPointSize(true);
    if (m_pointSizeFromVertex)
        m_vo1->draw(m_nStars);
    else
        m_vo2->draw(m_nStars);
    gpu::setProgramPointSize(false);
    m_nStars = 0;
}

void PointStarVertexBuffer::makeCurrent()
{
    auto &owner = m_renderer.starPipelineOwner();
    if (m_prog == nullptr)
        return;

    owner.setActive(this);  // flushes whoever held the pipeline before

    setupVertexArrayObject();

    m_prog->use();
    m_prog->setMVPMatrices(m_renderer.getCurrentProjectionMatrix(), m_renderer.getCurrentModelViewMatrix());
    if (!m_pointSizeFromVertex)
    {
        m_prog->pointScale = m_pointScale;
        m_renderer.device().setVertexConstant(CelestiaGLProgram::PointSizeAttributeIndex, 1.0f);
    }
}

void PointStarVertexBuffer::setupVertexArrayObject()
{
    if (m_initialized)
        return;

    m_initialized = true;

    m_bo = m_renderer.device().createBuffer(gpu::Buffer::Type::Vertex,
                                            sizeof(StarVertex) * m_capacity,
                                            gpu::Buffer::Usage::Stream);
    m_vo1 = std::make_unique<gpu::VertexObject>(m_renderer.device().createVertexObject(gpu::VertexObject::Primitive::Points));
    m_vo2 = std::make_unique<gpu::VertexObject>(m_renderer.device().createVertexObject(gpu::VertexObject::Primitive::Points));

    m_vo1->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, position));

    m_vo1->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::ColorAttributeIndex,
        4,
        gpu::VertexObject::DataType::UnsignedByte,
        true,
        sizeof(StarVertex),
        offsetof(StarVertex, color));

    m_vo1->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::PointSizeAttributeIndex,
        1,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, size));

    m_vo2->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(StarVertex),
        offsetof(StarVertex, position));

    m_vo2->addVertexBuffer(
        m_bo,
        CelestiaGLProgram::ColorAttributeIndex,
        4,
        gpu::VertexObject::DataType::UnsignedByte,
        true,
        sizeof(StarVertex),
        offsetof(StarVertex, color));
}

void PointStarVertexBuffer::finish()
{
    render();
    m_renderer.starPipelineOwner().clearIfActive(this);
}

void PointStarVertexBuffer::setTexture(Texture *texture)
{
    m_texture = texture;
}

void PointStarVertexBuffer::setPointScale(float pointSize)
{
    m_pointScale = pointSize;
}
