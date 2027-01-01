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

#include <algorithm>
#include <cstdint>
#include <numbers>

#include <Eigen/Core>

#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celmath/mathlib.h>
#include "buffer.h"
#include "skylinerenderer.h"
#include "vertexobject.h"

namespace celestia::render
{

namespace
{

constexpr unsigned int arrowSections = 30U;

std::vector<Eigen::Vector3f>
getArrowVertices()
{
    constexpr float shaftLength  = 0.85f;
    constexpr float headLength   = 0.10f;
    constexpr float shaftRadius  = 0.010f;
    constexpr float headRadius   = 0.025f;

    constexpr unsigned int totalVertices = arrowSections * 3U + 3U;

    std::vector<Eigen::Vector3f> vertices;
    vertices.reserve(totalVertices);
    vertices.emplace_back(Eigen::Vector3f::Zero());
    vertices.emplace_back(0.0f, 0.0f, shaftLength);
    vertices.emplace_back(0.0f, 0.0f, shaftLength + headLength);

    for (unsigned int i = 0U; i < arrowSections; ++i)
    {
        float s;
        float c;
        math::sincos((static_cast<float>(i) * 2.0f * std::numbers::pi_v<float>) / arrowSections, s, c);

        vertices.emplace_back(shaftRadius * s, shaftRadius * c, 0.0f);
        vertices.emplace_back(shaftRadius * s, shaftRadius * c, shaftLength);
        vertices.emplace_back(headRadius * s, headRadius * c, shaftLength);
    }

    return vertices;
}

std::vector<std::uint16_t>
getArrowIndices()
{
    constexpr unsigned int circleSize = (arrowSections + 1U) * 3U;
    constexpr unsigned int shaftSize = 3U + arrowSections * 6U;
    constexpr unsigned int annulusSize = (arrowSections + 1U) * 3U;
    constexpr unsigned int headSize = (arrowSections + 1U) * 3U;

    constexpr unsigned int totalSize = circleSize + shaftSize + annulusSize + headSize;

    std::vector<std::uint16_t> indices(totalSize, std::uint16_t(0));

    std::uint16_t* const circle = indices.data();
    std::uint16_t* const shaft = circle + circleSize;
    std::uint16_t* const annulus = shaft + shaftSize;
    std::uint16_t* const head = annulus + annulusSize;

    std::uint16_t* circlePtr = circle;
    std::uint16_t* shaftPtr = shaft;
    std::uint16_t* annulusPtr = annulus;
    std::uint16_t* headPtr = head;

    constexpr std::uint16_t vZero = 0;
    constexpr std::uint16_t v3 = 1;
    constexpr std::uint16_t v4 = 2;
    for (unsigned int i = 0U; i <= arrowSections; ++i)
    {
        unsigned int idx = i < arrowSections ? i : 0;
        auto v0 = static_cast<std::uint16_t>(3U + idx * 3U);
        auto v1 = static_cast<std::uint16_t>(v0 + 1U);
        auto v2 = static_cast<std::uint16_t>(v0 + 2U);

        // Circle at bottom
        if (i > 0)
            *(circlePtr++) = v0;
        *(circlePtr++) = vZero;
        *(circlePtr++) = v1;

        // Shaft
        if (i > 0)
        {
            *(shaftPtr++) = v0; // left triangle

            *(shaftPtr++) = v0; // right
            *(shaftPtr++) = static_cast<std::uint16_t>(idx * 3U + 1U) ; // v1Prev
            *(shaftPtr++) = v1;
        }
        *(shaftPtr++) = v0; // left
        *(shaftPtr++) = v1;

        // Annulus
        if (i > 0)
            *(annulusPtr++) = v2;
        *(annulusPtr++) = v2;
        *(annulusPtr++) = v3;

        // Head
        if (i > 0)
            *(headPtr++) = v2;
        *(headPtr++) = v4;
        *(headPtr++) = v2;
    }

    *circlePtr = circle[1];
    *shaftPtr = shaft[0];
    *annulusPtr = annulus[1];
    *headPtr = head[1];

    return indices;
}

constexpr unsigned int circleSubdivisions = 100U;

} // end unnamed namespace

ArrowRenderer::~ArrowRenderer() = default;

ArrowRenderer::ArrowRenderer(const Renderer& renderer) :
    m_vo(renderer.device().createVertexObject(gpu::VertexObject::Primitive::Triangles)),
    m_lineRenderer(renderer, 1.0f, LineRenderer::PrimType::Lines, LineRenderer::StorageType::Static)
{
    auto vertices = getArrowVertices();
    auto indices = getArrowIndices();

    auto upload = [&](gpu::Buffer::Type type, std::span<const std::byte> data)
    {
        auto& device = renderer.device();
        if (!device.requiresExplicitPasses())
            return device.createBuffer(type, data);
        auto buffer = device.createBuffer(type, data.size(), gpu::Buffer::Usage::Static);
        if (buffer)
            buffer->setSubData(0, data);
        return buffer;
    };
    auto vertexBuffer = upload(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{vertices}));
    if (!vertexBuffer)
        return;
    auto indexBuffer = upload(gpu::Buffer::Type::Index, std::as_bytes(std::span{indices}));
    if (!indexBuffer)
        return;
    m_vo.addVertexBuffer(vertexBuffer,
                         CelestiaGLProgram::VertexCoordAttributeIndex,
                         3,
                         gpu::VertexObject::DataType::Float);
    m_vo.setCount(static_cast<int>(indices.size()));
    m_vo.setIndexBuffer(indexBuffer, 0, gpu::VertexObject::IndexType::UnsignedShort);

    if (!renderer.device().requiresExplicitPasses())
    {
        ShaderProperties shaderProperties;
        shaderProperties.texUsage = TexUsage::VertexColors;
        shaderProperties.lightModel = LightingModel::UnlitModel;
        shaderProperties.applyCameraExposure = false;
        m_prog = renderer.getShaderManager().getShader(shaderProperties);
    }

    // X, Y and Z labels share one static segment buffer.
    m_lineRenderer.addSegment({0, 0, 0}, {1, 0, 1});
    m_lineRenderer.addSegment({1, 0, 0}, {0, 0, 1});
    m_lineRenderer.addSegment({0, 0, 1}, {0.5f, 0, 0.5f});
    m_lineRenderer.addSegment({1, 0, 1}, {0.5f, 0, 0.5f});
    m_lineRenderer.addSegment({0.5f, 0, 0}, {0.5f, 0, 0.5f});
    m_lineRenderer.addSegment({0, 0, 1}, {1, 0, 1});
    m_lineRenderer.addSegment({1, 0, 1}, {0, 0, 0});
    m_lineRenderer.addSegment({0, 0, 0}, {1, 0, 0});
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

void
ReferenceMarkRenderer::beginFrame(gpu::RenderPassEncoder& pass)
{
    m_pass = &pass;
    m_nextUniform = m_nextRegion = 0;
    const auto alignment = m_renderer.device().uniformBufferOffsetAlignment();
    m_stride = (sizeof(SkyLineParams) + alignment - 1) / alignment * alignment;
}

void
ReferenceMarkRenderer::setPipelineState(gpu::PipelineState state)
{
    if (m_pass)
    {
        m_state = state;
        m_bound = nullptr;
    }
    else
    {
        m_renderer.setPipelineState(state);
    }
}

bool
ReferenceMarkRenderer::beginArrows(gpu::PipelineState state)
{
    setPipelineState(state);
    if (m_pass)
        return arrowRenderer().vertexObject().count() != 0 && bindPipeline(arrowRenderer().vertexObject(), false);
    auto* program = arrowRenderer().program();
    if (!program)
        return false;
    program->setCameraExposure(m_renderer.getSceneLightScale());
    program->use();
    return true;
}

bool
ReferenceMarkRenderer::drawArrow(const Matrices& m, const Eigen::Vector4f& color)
{
    auto& arrow = arrowRenderer();
    if (m_pass)
    {
        return reserveUniform() &&
               draw(arrow.vertexObject(), m, color, Eigen::Vector3f::Zero(), 0);
    }
    arrow.program()->setMVPMatrices(*m.projection, *m.modelview);
    m_renderer.device().setVertexConstant(CelestiaGLProgram::ColorAttributeIndex, color.x(), color.y(), color.z(), color.w());
    return gpu::ImmediatePass(m_renderer.device()).draw(arrow.vertexObject());
}

bool
ReferenceMarkRenderer::prepareLine(LineRenderer& line, std::size_t maxVertices)
{
    const bool stream = maxVertices != 0;
    if (stream)
        line.startLineUpdate(*m_pass);
    else
        line.m_useTriangles = !m_pass->trySetLineWidth(line.rasterized_width());

    const bool wide = line.m_useTriangles;
    auto& vertices = wide ? line.m_trVO : line.m_lnVO;
    auto& buffer = wide ? line.m_trBO : line.m_lnBO;
    if (!vertices.created())
    {
        std::span<const std::byte> data;
        if (!stream)
        {
            if (wide)
                line.triangulate_and_segment();
            data = !wide ? std::as_bytes(std::span{line.m_vertices}) :
                   line.m_primType == LineRenderer::PrimType::Lines ? std::as_bytes(std::span{line.m_segments}) :
                                                                     std::as_bytes(std::span{line.m_verticesTr});
        }
        if (wide)
            line.create_vbo_triangles(stream ? 2 * (maxVertices + 1) * sizeof(LineRenderer::LineVertex) : data.size());
        else
            line.create_vbo_lines(stream ? maxVertices * sizeof(LineRenderer::Vertex) : data.size());
        if (buffer && !stream)
            buffer->setSubData(0, data);
        line.m_segments.clear();
        line.m_verticesTr.clear();
    }
    return buffer && bindPipeline(vertices, wide);
}

bool
ReferenceMarkRenderer::drawLine(LineRenderer& line, const Matrices& m, const Color& color, int count, int offset)
{
    if (!m_pass)
    {
        if (!line.m_inUse && line.m_storageType == LineRenderer::StorageType::Static)
            line.m_useTriangles = false;
        line.render(m, color, count, offset);
        return true;
    }
    if (line.m_storageType == LineRenderer::StorageType::Stream)
    {
        // The terminator pipeline and fixed-capacity buffer were acquired before tessellation.
        if (line.m_useTriangles)
        {
            line.close_strip();
            line.m_trBO->setSubData(0, std::as_bytes(std::span{line.m_verticesTr}));
        }
        else
        {
            line.m_lnBO->setSubData(0, std::as_bytes(std::span{line.m_vertices}));
        }
        ++m_nextRegion;
    }
    else
    {
        if ((!line.m_inUse && !prepareLine(line)) || !reserveUniform())
            return false;
        line.m_inUse = true;
    }
    const bool wide = line.m_useTriangles;
    const int factor = line.lineVertexFactor();
    auto& vertices = wide ? line.m_trVO : line.m_lnVO;
    vertices.setCount(count * factor);
    return draw(vertices, m, color.toVector4(), line.lineWidths(false), offset * factor);
}

bool
ReferenceMarkRenderer::bindPipeline(const gpu::VertexObject& vertices, bool wide)
{
    auto& device = m_renderer.device();
    auto& shaders = m_renderer.getShaderManager();
    const auto layout = vertices.layout();
    const auto target = m_pass->targetLayout();
    const bool transparent = m_renderer.getTransparentBackground();
    auto it = std::find_if(m_pipelines.begin(), m_pipelines.end(), [&](const Pipeline& p)
    {
        return p.target == target && p.state == m_state && p.transparent == transparent &&
               p.wide == wide && p.primitive == layout.primitive;
    });
    if (it == m_pipelines.end())
    {
        const auto options = wide ? StaticShaderOptions::LineAsTriangles : StaticShaderOptions::None;
        auto* program = shaders.getShader(StaticShader::SkyLine, options);
        if (!program)
            return false;
        auto pipeline = device.createRenderPipeline({
            program->shaderProgram(), layout, target, m_state, transparent,
            wide || layout.primitive == gpu::VertexObject::Primitive::Triangles });
        it = m_pipelines.insert(it, { target, m_state, transparent, wide, layout.primitive, std::move(pipeline) });
    }
    if (!it->pipeline || (it->pipeline.get() != m_bound && !m_pass->setPipeline(*it->pipeline)))
        return false;
    m_bound = it->pipeline.get();
    return true;
}

bool
ReferenceMarkRenderer::reserveUniform()
{
    auto& device = m_renderer.device();
    const auto page = m_nextUniform / PageSize;
    if (page == m_uniforms.size())
        m_uniforms.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, m_stride * PageSize, gpu::Buffer::Usage::Stream));
    return m_uniforms[page] != nullptr;
}

bool
ReferenceMarkRenderer::draw(gpu::VertexObject& vertices, const Matrices& m, const Eigen::Vector4f& color,
                            const Eigen::Vector3f& widths, int offset)
{
    auto& buffer = m_uniforms[m_nextUniform / PageSize];
    const auto pos = (m_nextUniform++ % PageSize) * m_stride;
    SkyLineParams params{ *m.projection * *m.modelview, color,
                          widths.x(), widths.y(), widths.z(), m_renderer.getSceneLightScale(),
                          Eigen::Vector4f::Zero() };
    buffer->setSubData(pos, std::as_bytes(std::span{ &params, 1 }));
    return m_pass->setUniformBuffer(SkyLineParams::Slot, *buffer, pos) && m_pass->draw(vertices, 1, offset);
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

LineRenderer*
ReferenceMarkRenderer::visibleRegionRenderer(std::size_t maxVertices)
{
    if (m_pass && !reserveUniform())
        return nullptr;
    const auto index = m_pass ? m_nextRegion : 0;
    if (index == m_visibleRegions.size())
        m_visibleRegions.push_back(std::make_unique<LineRenderer>(m_renderer, 1.0f, LineRenderer::PrimType::LineStrip,
            m_pass ? LineRenderer::StorageType::Stream : LineRenderer::StorageType::Dynamic));
    auto& line = *m_visibleRegions[index];
    line.clear();
    if (!m_pass)
    {
        line.startUpdate();
        return &line;
    }
    return prepareLine(line, maxVertices) ? &line : nullptr;
}

} // end namespace celestia::render
