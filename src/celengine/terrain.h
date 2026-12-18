// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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

void readTerrain(Surface&, const util::AssociativeArray&, TexturePaths&,
                 const std::filesystem::path&, const std::optional<std::filesystem::path>&,
                 const std::optional<std::filesystem::path>& groundMap = std::nullopt);

// Two longitude roots; each level doubles the resolution on both axes.
struct TerrainBounds
{
    using Range = TerrainRange;
    std::vector<std::vector<Range>> levels;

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

    static std::unique_ptr<TerrainData> load(const std::filesystem::path&);
    std::unique_ptr<Texture> upload(ResourceSystem*);
};

class TerrainTexture final : public ImageTexture
{
public:
    explicit TerrainTexture(TerrainData&&);
    bool warnedMaterial{ false };
    TerrainBounds bounds;
    std::unique_ptr<TerrainTiles> tiles;
};
}
