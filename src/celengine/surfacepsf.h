// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <Eigen/Core>
#include <vector>
#include <celrender/device.h>
#include "pointstarrenderer.h"
#include "shadermanager.h"

class Body;
class LightingState;
class Renderer;
struct Matrices;
struct Surface;

namespace celestia::engine
{

struct alignas(16) SurfacePsfParams
{
    static constexpr unsigned int Slot = 1;
    Eigen::Vector4f rect;
    Eigen::Vector2f axis, across;
    Eigen::Vector3f radiance;
    float cosPhase, depth, radius, extent, padding{};
};
static_assert(sizeof(SurfacePsfParams) == 64);

class SurfacePsf
{
public:
    SurfacePsf(gpu::Device& device, CelestiaGLProgram& shader) :
        m_shader(shader), m_quad(device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip)) {}
    void beginFrame() { m_next = 0; }
    bool prepare(Renderer&, gpu::RenderPassEncoder&);
    void prepareLighting(const LightingState&, float radius, float meshRadius,
                         const Eigen::Vector3f& position, float lunarLambert);
    void composite(Renderer&, gpu::RenderPassEncoder&, const LightingState&, const Surface&, const Body&,
                   const Eigen::Vector3f& position, const Matrices&);

    detail::SurfacePsfWeights weights{};
    float projectedRadius{};

private:
    std::array<float, MaxShaderLights> m_flux{};
    CelestiaGLProgram& m_shader;
    gpu::VertexObject m_quad;
    std::unique_ptr<gpu::RenderPipeline> m_pipeline;
    std::vector<gpu::Buffer::SharedPtr> m_uniforms;
    std::size_t m_next{};
};

} // namespace celestia::engine
