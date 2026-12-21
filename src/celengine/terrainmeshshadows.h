// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <Eigen/Core>
#include <Eigen/Geometry>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

class Body;
class FramebufferObject;
class LightingState;
class Observer;
class Renderer;
struct RenderInfo;
struct Surface;

namespace celestia::math
{
class Frustum;
}

namespace celestia::engine
{
class ResourceSystem;
class TerrainRenderer;

// Subtract planet-sized translations before narrowing to GPU precision.
Eigen::Matrix4f localShadowTransform(
    const Eigen::Matrix4f &light,
    const Eigen::Vector3d &center,
    const Eigen::Vector3d &origin,
    const Eigen::Matrix3d &basis);

Eigen::Vector3d terrainMeshPosition(
    const Eigen::Vector3d &direction,
    const Eigen::Vector3d &axes,
    double                 elevation);

class TerrainMeshShadows
{
public:
    TerrainMeshShadows();
    ~TerrainMeshShadows();
    void prepare(
        Renderer &,
        const ResourceSystem &,
        const Body &,
        const Observer &,
        const LightingState &,
        RenderInfo &,
        const Eigen::Quaternionf &orientation,
        const Eigen::Vector3f    &scale,
        int                       viewportSpan,
        const math::Frustum      *viewFrustum = nullptr);

private:
    struct GridAxis
    {
        const Observer *observer;
        const Body     *planet;
        std::uint64_t   frame;
        Eigen::Vector3f axis;
    };
    std::vector<GridAxis> movingAxes;
    // Mesh LOD tolerance of each local caster, reused when it is drawn as a receiver.
    std::vector<std::pair<const Body *, float>> localMeshes;

    const Body                        *parent{ nullptr };
    const Observer                    *observer{ nullptr };
    const Surface                     *surface{ nullptr };
    std::uint64_t                      frame{};
    int                                mapSize{};
    double                             time{};
    double                             gatherDistance{};
    Eigen::Vector3d                    eye{ Eigen::Vector3d::Zero() };
    Eigen::Vector3f                    sunDirection{ Eigen::Vector3f::Zero() };
    Eigen::Vector3d                    center{ Eigen::Vector3d::Zero() };
    Eigen::Matrix4f                    light{ Eigen::Matrix4f::Identity() };
    Eigen::Quaterniond                 rotation{ Eigen::Quaterniond::Identity() };
    std::unique_ptr<FramebufferObject> buffer;
    std::unique_ptr<FramebufferObject> meshBuffer;
    std::unique_ptr<TerrainRenderer>   terrain;
    bool                               ready{ false };
};
} // namespace celestia::engine
