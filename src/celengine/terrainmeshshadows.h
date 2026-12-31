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
class LightingState;
class Observer;
class Renderer;
struct RenderInfo;
struct Surface;

namespace celestia::gpu { class RenderTarget; }

namespace celestia::math
{
class Frustum;
}

namespace celestia::engine
{
class ResourceSystem;
class TerrainRenderer;
struct MeshResources;

Eigen::Vector3d terrainMeshPosition(
    const Eigen::Vector3d &direction,
    const Eigen::Vector3d &axes,
    double                 elevation);

class TerrainMeshShadows
{
public:
    static constexpr double MaxMeshDistance = 64.0;

    TerrainMeshShadows();
    ~TerrainMeshShadows();
    void beginFrame() { nextMap = nextTarget = 0; }
    void prepare(
        Renderer &,
        const ResourceSystem &,
        const Body &,
        std::uint64_t modelId,
        const Observer &,
        const LightingState &,
        RenderInfo &,
        const Eigen::Quaternionf &orientation,
        const Eigen::Vector3f    &scale,
        int                       viewportSpan,
        const math::Frustum      &viewFrustum);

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
    struct LocalMesh
    {
        const Body *body;
        std::uint64_t modelId;
        float unitsPerPixel;
        bool receives;
    };
    struct Targets
    {
        std::unique_ptr<gpu::RenderTarget> combined, meshOnly;
        bool triedCombined{}, triedMeshOnly{};
    };
    struct Maps
    {
        std::size_t targetIndex{};
        const Body *parent{};
        Eigen::Vector3f sunDirection{ Eigen::Vector3f::Zero() };
        std::vector<LocalMesh> localMeshes;
        Eigen::Vector3d center{ Eigen::Vector3d::Zero() };
        Eigen::Matrix4f light{ Eigen::Matrix4f::Identity() };
        Eigen::Matrix4f meshLight{ Eigen::Matrix4f::Identity() };
        // Center and magnification of the near map in the wide mesh map's texture coordinates.
        Eigen::Vector3f nearShadow{ Eigen::Vector3f::Zero() };
        Eigen::Quaterniond rotation{ Eigen::Quaterniond::Identity() };
        bool hasTerrainMap{};
        bool ready{};
    };
    std::vector<Maps> maps;
    std::size_t nextMap{};
    std::vector<Targets> targetPool;
    std::size_t nextTarget{};
    std::unique_ptr<MeshResources> meshResources;
    std::unique_ptr<TerrainRenderer> wideTerrain;
    std::unique_ptr<TerrainRenderer> nearTerrain;
};
} // namespace celestia::engine
