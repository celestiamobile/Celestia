// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <Eigen/Core>
#include <celrender/vertexobject.h>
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
    SurfacePsf(gpu::Device& device, CelestiaGLProgram& shader) :
        m_shader(shader), m_quad(device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip)) {}
    void prepareLighting(const LightingState&, float radius, float meshRadius,
                         const Eigen::Vector3f& position, float lunarLambert);
    void composite(Renderer&, const LightingState&, const Surface&, const Body&,
                   const Eigen::Vector3f& position, const Matrices&);

    detail::SurfacePsfWeights weights{};
    float projectedRadius{};

private:
    std::array<float, MaxShaderLights> m_flux{};
    CelestiaGLProgram& m_shader;
    gpu::VertexObject m_quad;
};

} // namespace celestia::engine
