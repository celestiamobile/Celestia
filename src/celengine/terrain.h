// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "texture.h"
#include "terraintiles.h"

struct Surface;
namespace celestia::util { class AssociativeArray; }

namespace celestia::engine
{
class TexturePaths;
struct SurfaceRegion;
using TerrainMaterials = std::array<std::unique_ptr<VirtualTexture>, 3>;

void readTerrain(Surface&, const util::AssociativeArray&, TexturePaths&,
                 const std::filesystem::path&, const std::optional<std::filesystem::path>&,
                 const std::optional<std::filesystem::path>& groundMap = std::nullopt);

// Two longitude roots; each level doubles the resolution on both axes.
struct TerrainBounds
{
    using Range = TerrainRange;
    struct ByteRange
    {
        std::uint8_t low{}, high{};
        ByteRange() = default;
        ByteRange(Range r) : low(static_cast<std::uint8_t>(r.low)), high(static_cast<std::uint8_t>(r.high)) {}
        operator Range() const { return {static_cast<float>(low), static_cast<float>(high)}; }
    };
    std::vector<std::vector<ByteRange>> levels;
    std::vector<std::vector<Range>> wideLevels;
    int levelCount() const { return static_cast<int>(levels.empty() ? wideLevels.size() : levels.size()); }

    explicit TerrainBounds(const Image&);
    Range at(int level, int x, int y) const;
    static constexpr int ClearanceLevel = 6;
    float clearance(const Eigen::Vector3f& direction, float distance, const Eigen::Vector3f& axes,
                    float low, float high, float target) const;
};

struct TerrainData
{
    std::unique_ptr<Image> image;
    TerrainBounds bounds;
    std::unique_ptr<TerrainTiles> tiles;
    TerrainMaterials materials;
    float levels{ 255.0f };

    static std::unique_ptr<TerrainData> load(const std::filesystem::path&,
                                             std::shared_ptr<const SurfaceRegion> = {});
    bool fitsTextureLimit(const gpu::Device* = nullptr) const;
    std::unique_ptr<Texture> upload(ResourceSystem&);
};

class TerrainTexture final : public ImageTexture
{
public:
    TerrainTexture(gpu::Device&, TerrainData&&);
    bool warnedMaterial{ false };
    bool wide;
    int uploadComponents;
    float levels;
    TerrainBounds bounds;
    std::unique_ptr<TerrainTiles> tiles;
    TerrainMaterials materials;
};
}
