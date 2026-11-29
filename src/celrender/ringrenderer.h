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

#include <Eigen/Core>

#include "gl/buffer.h"
#include "gl/vertexobject.h"

class CelestiaGLProgram;
class LightingState;
struct Matrices;
class Renderer;
struct RenderInfo;
struct RingSystem;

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
                     bool excludeFar = false);

private:
    void initializeLOD(unsigned int, std::uint32_t);
    void renderLOD(unsigned int, std::uint32_t);
    void renderScreenRing(CelestiaGLProgram&, unsigned int level, std::uint32_t nSections, const Matrices&,
                          const Eigen::Matrix3d& fromNdc, float inner, float outer,
                          float nearDistance, float farDistance, bool excludeFar);
    int uploadSlice(const Eigen::Matrix3d& fromNdc, const Matrices&, float outer,
                    float nearDistance, float farDistance, bool excludeFar);
    void stampSilhouette(CelestiaGLProgram&, unsigned int level, std::uint32_t nSections);

    static constexpr unsigned int nLODs = 4;

    std::array<float, nLODs - 1> sectionScales;
    std::array<gl::VertexObject, nLODs> vertexObjects;
    gl::Buffer::SharedPtr sliceBuffer;
    gl::VertexObject sliceObject;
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
