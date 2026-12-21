// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <Eigen/Core>
#include <celrender/gl/vertexobject.h>
#include "pointstarrenderer.h"
#include "shadermanager.h"

class Body;
class LightingState;
class Renderer;
struct Matrices;
struct Surface;

namespace celestia::engine
{

class SurfacePsf
{
public:
    explicit SurfacePsf(CelestiaGLProgram& shader) : m_shader(shader) {}
    void prepareLighting(const LightingState&, float radius, float meshRadius,
                         const Eigen::Vector3f& position, float lunarLambert);
    void composite(Renderer&, const LightingState&, const Surface&, const Body&,
                   const Eigen::Vector3f& position, const Matrices&);

    detail::SurfacePsfWeights weights{};
    float projectedRadius{};

private:
    std::array<float, MaxShaderLights> m_flux{};
    CelestiaGLProgram& m_shader;
    gl::VertexObject m_quad{ gl::VertexObject::Primitive::TriangleStrip };
};

} // namespace celestia::engine
