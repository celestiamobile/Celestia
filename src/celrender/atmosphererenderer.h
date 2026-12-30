// atmosphererenderer.h
//
// Copyright (C) 2001-present, Celestia Development Team
// Original version Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celutil/color.h>
#include "buffer.h"
#include "rendertarget.h"
#include "vertexobject.h"

struct Atmosphere;
class Renderer;
struct RenderInfo;
class LightingState;
struct Matrices;
namespace celestia::gpu
{
class RenderPassEncoder;
class RenderPipeline;
}

namespace celestia::math
{
class Frustum;
}

namespace celestia::render
{

class AtmosphereRenderer
{
public:
    explicit AtmosphereRenderer(Renderer &renderer);
    ~AtmosphereRenderer();
    AtmosphereRenderer(const AtmosphereRenderer&) = delete;
    AtmosphereRenderer(AtmosphereRenderer&&) = delete;
    AtmosphereRenderer& operator=(const AtmosphereRenderer&) = delete;
    AtmosphereRenderer& operator=(AtmosphereRenderer&&) = delete;

    void renderLegacy(
        const Atmosphere         &atmosphere,
        const LightingState      &ls,
        const Eigen::Vector3f    &center,
        const Eigen::Quaternionf &orientation,
        const Eigen::Vector3f    &semiAxes,
        const Eigen::Vector3f    &sunDirection,
        float                     pixSize,
        bool                      lit,
        const Matrices           &m,
        gpu::RenderPassEncoder   *pass);

    void render(
        const RenderInfo         &ri,
        const Atmosphere         &atmosphere,
        const LightingState      &ls,
        const Eigen::Quaternionf &planetOrientation,
        const Eigen::Vector3f    &bodyScale,
        const math::Frustum      &frustum,
        const Matrices           &m,
        gpu::RenderPassEncoder   *pass);

    void initGL();
    void beginFrame() { m_nextSky = 0; }

private:
    struct SkyBuffers
    {
        gpu::VertexObject vertices;
        gpu::Buffer::SharedPtr positions, indices, uniform;
    };
    SkyBuffers& createSkyBuffers();

    void computeLegacy(
        const Atmosphere         &atmosphere,
        const LightingState      &ls,
        const Eigen::Vector3f    &center,
        const Eigen::Quaternionf &orientation,
        const Eigen::Vector3f    &semiAxes,
        const Eigen::Vector3f    &sunDirection,
        float                     pixSize,
        bool                      lit);

    struct SkyVertex
    {
        std::array<float,        3> position;
        std::array<std::uint8_t, 4> color;
    };

    struct SkyContourPoint
    {
        Eigen::Vector3f v;
        Eigen::Vector3f eyeDir;
        float centerDist;
        float eyeDist;
        float cosSkyCapAltitude;
    };

    Renderer                     &m_renderer;
    std::vector<SkyVertex>        m_skyVertices;
    std::vector<std::uint16_t>    m_skyIndices;
    std::vector<SkyContourPoint>  m_skyContour;
    std::vector<SkyBuffers>        m_skies;
    std::size_t                    m_nextSky{};
    std::optional<gpu::RenderTarget::Layout> m_target;
    bool m_transparent{};
    std::unique_ptr<gpu::RenderPipeline> m_pipeline;
    bool                          m_initialized{ false };
};

} // namespace celestia::render
