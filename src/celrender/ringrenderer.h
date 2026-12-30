// ringrenderer.h
//
// Copyright (C) 2006-2024, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <Eigen/Core>

#include "buffer.h"
#include "device.h"
#include "vertexobject.h"

class CelestiaGLProgram;
class LightingState;
struct Matrices;
class Renderer;
class Texture;
struct RenderInfo;
struct RingSystem;

namespace celestia::engine { struct RingParams; }

namespace celestia::render
{

enum class RingRenderHalf : int
{
    Both,
    Near,
    Far,
};

class RingRenderer
{
public:
    explicit RingRenderer(Renderer&);
    ~RingRenderer() = default;
    void invalidateCoverage() { coverage.reset(); }
    void beginFrame()
    {
        coverage.reset();
        stencilReference = 0;
        nextUniform = nextSlice = 0;
    }

    void renderRings(const RingSystem& rings,
                     const RenderInfo& ri,
                     const LightingState& ls,
                     float planetRadius,
                     float planetOblateness,
                     bool renderShadow,
                     float segmentSizeInPixels,
                     const Matrices &m,
                     bool inside,
                     RingRenderHalf renderHalf,
                     float atmosphereRadius,
                     float nearPlaneDistance,
                     float farPlaneDistance,
                     bool excludeFar,
                     gpu::RenderPassEncoder* pass);

private:
    bool draw(gpu::RenderPassEncoder&, CelestiaGLProgram&, gpu::VertexObject&, const engine::RingParams&,
              Texture*, gpu::PipelineState, gpu::StencilMode);
    struct Pipeline
    {
        const gpu::ShaderProgram* shader;
        gpu::RenderTarget::Layout target;
        gpu::PipelineState state;
        bool transparent;
        gpu::StencilMode stencil;
        std::unique_ptr<gpu::RenderPipeline> pipeline;
    };
    std::vector<Pipeline> pipelines;
    std::vector<gpu::Buffer::SharedPtr> uniforms;
    std::unique_ptr<gpu::SamplerState> sampler;
    unsigned int stencilReference{};
    std::size_t nextUniform{}, nextSlice{};
    void initializeLOD(unsigned int, std::uint32_t);
    void renderLOD(unsigned int, std::uint32_t);
    void renderScreenRing(CelestiaGLProgram&, unsigned int level, std::uint32_t nSections, const Matrices&,
                          const Eigen::Matrix3d& fromNdc, float inner, float outer,
                          float nearDistance, float farDistance, bool excludeFar,
                          gpu::RenderPassEncoder*, engine::RingParams*, Texture*);
    gpu::VertexObject* uploadSlice(const Eigen::Matrix3d& fromNdc, const Matrices&, float outer,
                                   float nearDistance, float farDistance, bool excludeFar);
    void stampSilhouette(CelestiaGLProgram&, unsigned int level, std::uint32_t nSections);

    static constexpr unsigned int nLODs = 4;

    std::array<float, nLODs - 1> sectionScales;
    std::array<gpu::VertexObject, nLODs> vertexObjects;
    struct Slice
    {
        gpu::Buffer::SharedPtr buffer;
        gpu::VertexObject object;
    };
    std::vector<Slice> slices;
    struct Coverage
    {
        Eigen::Matrix4f mvp;
        std::array<int, 4> viewport;
        float inner, outer;
        unsigned int level;
        bool operator==(const Coverage&) const = default;
    };
    std::optional<Coverage> coverage;
    Renderer& renderer;
};

} // end namespace celestia::render
