// referencemarkrenderer.h
//
// Copyright (C) 2025, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <vector>

#include "buffer.h"
#include "commandencoder.h"
#include "pipeline.h"
#include "vertexobject.h"
#include "linerenderer.h"

class CelestiaGLProgram;

namespace celestia::render
{

class ArrowRenderer //NOSONAR
{
public:
    explicit ArrowRenderer(const Renderer& renderer);
    ~ArrowRenderer();

    CelestiaGLProgram* program() const { return m_prog; }
    gpu::VertexObject& vertexObject() noexcept { return m_vo; }
    LineRenderer& lineRenderer() { return m_lineRenderer; }

private:
    CelestiaGLProgram* m_prog{};
    gpu::VertexObject m_vo;
    LineRenderer m_lineRenderer;
};

class PlanetGridRenderer
{
public:
    explicit PlanetGridRenderer(const Renderer& renderer);

    LineRenderer& latitudeRenderer() { return m_latitudeRenderer; }
    LineRenderer& equatorRenderer() { return m_equatorRenderer; }
    LineRenderer& longitudeRenderer() { return m_longitudeRenderer; }

private:
    LineRenderer m_latitudeRenderer;
    LineRenderer m_equatorRenderer;
    LineRenderer m_longitudeRenderer;
};

class ReferenceMarkRenderer
{
public:
    explicit ReferenceMarkRenderer(Renderer&);

    Renderer& renderer() { return m_renderer; }
    void beginFrame(gpu::RenderPassEncoder&);
    void endFrame() { m_pass = nullptr; }
    void setPipelineState(gpu::PipelineState);
    bool beginArrows(gpu::PipelineState);
    bool drawArrow(const Matrices&, const Eigen::Vector4f&);
    bool drawLine(LineRenderer&, const Matrices&, const Color&, int count, int offset = 0);
    ArrowRenderer& arrowRenderer();
    PlanetGridRenderer& planetGridRenderer();
    LineRenderer* visibleRegionRenderer(std::size_t maxVertices);

private:
    bool prepareLine(LineRenderer&, std::size_t maxVertices = 0);
    bool bindPipeline(const gpu::VertexObject&, bool wide);
    bool reserveUniform();
    bool draw(gpu::VertexObject&, const Matrices&, const Eigen::Vector4f&, const Eigen::Vector3f& widths,
              int offset);
    struct Pipeline
    {
        gpu::RenderTarget::Layout target;
        gpu::PipelineState state;
        bool transparent;
        bool wide;
        gpu::VertexObject::Primitive primitive;
        std::unique_ptr<gpu::RenderPipeline> pipeline;
    };
    Renderer& m_renderer;
    gpu::RenderPassEncoder* m_pass{};
    gpu::PipelineState m_state;
    gpu::RenderPipeline* m_bound{};
    std::vector<Pipeline> m_pipelines;
    std::vector<gpu::Buffer::SharedPtr> m_uniforms;
    static constexpr std::size_t PageSize = 32;
    std::size_t m_stride{};
    std::size_t m_nextUniform{}, m_nextRegion{};
    std::unique_ptr<ArrowRenderer> m_arrowRenderer;
    std::unique_ptr<PlanetGridRenderer> m_planetGridRenderer;
    std::vector<std::unique_ptr<LineRenderer>> m_visibleRegions;
};

} // end namespace celestia::render
