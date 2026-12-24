// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <compare>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "glsupport.h"
#include "terrainlod.h"
#include "terrainshadows.h"

class Body;
class CelestiaGLProgram;
class Observer;
struct RenderInfo;
struct Surface;
class Texture;

namespace celestia::engine
{
class ResourceSystem;
class TerrainTexture;
class TextureManager;
struct TerrainMaterialUsage
{
    bool surface, normal, albedo, regionalHeights;
};
inline constexpr float TerrainNearFraction = 0.001f;
const Surface* terrainSurface(const Body&, std::string_view);
float terrainInnerRadius(const Surface&, const Eigen::Vector3f& scale);
struct TerrainClearance
{
    float gap; // km
    float eyeRadius; // unit ellipsoid
};
TerrainClearance terrainClearance(TextureManager&, const Surface&, const Eigen::Vector3f& axes,
                                  const Eigen::Vector3f& eye, float target);

class TerrainRenderer
{
public:
    TerrainRenderer() = default;
    ~TerrainRenderer();
    TerrainRenderer(const TerrainRenderer&) = delete;
    TerrainRenderer& operator=(const TerrainRenderer&) = delete;

    static TerrainRenderer* prepare(std::unique_ptr<TerrainRenderer>&, TextureManager&, const ResourceSystem&,
                                    const Observer&, const Surface&, const RenderInfo&, const Eigen::Vector3f& axes, float pixelSize,
                                    const Eigen::Vector3f& eye, int viewportSpan);
    void render(const math::Frustum&, std::span<Texture* const>, CelestiaGLProgram&,
                std::size_t groundIndex = std::dynamic_extent);
    Texture* groundAlbedo(TextureManager&) const;
    TerrainMaterialUsage materialUsage() const;
    bool displaced() const { return high != low; }
    bool prepareShadows(Renderer&, const Eigen::Vector3f& sun, const Eigen::Vector3f& forward,
                        const Eigen::Vector3f& scale);
    void resetShadows() { shadows.reset(); }
    void retireShadows(std::uint64_t previous) { shadows.retire(previous); }

private:
    void init();
    struct Instance { float u, v, step, stitch; };
    struct Tile { int level, x, y; bool regional; auto operator<=>(const Tile&) const = default; };
    struct Draw { Tile tile; Instance instance; };
    TerrainLOD lod;
    TerrainShadows shadows;
    std::vector<Draw> draws;
    std::vector<Instance> instances;
    GLuint vao{ 0 }, indices{ 0 }, buffer{ 0 };
    TerrainTexture* heightMap{ nullptr };
    const Observer* historyObserver{ nullptr };
    const Surface* historySurface{ nullptr };
    std::uint64_t displayFrame{}, previousFrame{};
    Eigen::Vector3f eye, axes;
    int viewportSpan{};
    float low{}, high{}, pixelSize{}, pixWidth{};
};
}
