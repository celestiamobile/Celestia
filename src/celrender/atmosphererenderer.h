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
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celutil/color.h>
#include "gl/buffer.h"
#include "gl/vertexobject.h"
#include "legacyatmosphere.h"

struct Atmosphere;
class Renderer;
struct RenderInfo;
class LightingState;
struct Matrices;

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
        const Matrices           &m);

    void render(
        const RenderInfo         &ri,
        const Atmosphere         &atmosphere,
        const LightingState      &ls,
        const Eigen::Quaternionf &planetOrientation,
        const Eigen::Vector3f    &bodyScale,
        const math::Frustum      &frustum,
        const Matrices           &m);

    void initGL();

private:
    using SkyVertex = LegacyAtmosphereGeometry::Vertex;

    Renderer                     &m_renderer;
    LegacyAtmosphereGeometry     m_legacy;
    gl::Buffer::SharedPtr         m_bo;
    gl::Buffer::SharedPtr         m_ibo;
    gl::VertexObject              m_vo;
    bool                          m_initialized{ false };
};

} // namespace celestia::render
