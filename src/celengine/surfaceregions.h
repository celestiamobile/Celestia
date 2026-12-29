// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "terrainlod.h"
#include "virtualtex.h"

struct Surface;
namespace celestia::util { class AssociativeArray; }

namespace celestia::engine
{
class TexturePaths;
enum class RegionMap { Surface, Normal, Albedo, Height };

// Immutable snapshots let a copied surface keep its own catalog.
struct SurfaceRegion
{
    std::shared_ptr<const SurfaceRegion> previous;
    std::filesystem::path path;
    std::array<std::filesystem::path, 3> materials;
    std::string name;
    unsigned int heightTileSize{};
    float low{}, high{}, minimum{}, maximum{};
    bool landMaskInAlpha{};
};

// How atlas samples map to the composite's normalized elevation range.
struct SurveyPages
{
    float offset{ 0.0f }, scale{ 1.0f };
};

bool addSurfaceRegion(Surface&, const std::string&, const util::AssociativeArray&, TexturePaths&,
                      const std::filesystem::path&);

class SurfaceRegions
{
public:
    // The body's own height map may come from another texture resolution.
    explicit SurfaceRegions(std::shared_ptr<const SurfaceRegion>, RegionMap = RegionMap::Height,
                            const std::filesystem::path& bodyHeights = {});
    std::unique_ptr<VirtualTexture> index();
    std::unique_ptr<VirtualTexture> material(RegionMap) const;
    void attach(ResourceSystem&) const;
    const RegionalSplits& requiredSplits() const { return splits; }
    struct MaterialSelection
    {
        VirtualTexture* texture{};
        int lod{};
        int meshLevel{ -1 };
        VirtualTexture* resident{};
        int residentLod{};
    };
    MaterialSelection selectMaterial(int depth, int x, int y, int requested) const;
    static std::unique_ptr<Image> loadMaterial(const std::filesystem::path&, RegionMap, int size, bool srgb,
                                               std::function<bool(std::size_t)> reserve = {}, bool landMaskInAlpha = false);
    TerrainWindow fixedParent(const TerrainWindow&) const;
    // Effective source precision for gradient filtering and shadow bias.
    float levels() const;
    // One byte per sample is not enough to hold every survey's steps and elevation zero.
    bool wide() const;
    std::unique_ptr<Image> compose(int depth, int x, int y, bool* regional = nullptr) const;
    // A lone survey keeps its own bytes in the atlas. The shader places them in the
    // composite's range, so one byte per sample stays exact.
    std::optional<SurveyPages> separatePages() const;
    std::unique_ptr<Image> separatePage(int depth, int x, int y) const;

private:
    friend class TerrainTiles;
    struct DecodeCache
    {
        std::mutex mutex;
        std::array<std::pair<std::filesystem::path, std::shared_ptr<Image>>, 8> entries;
        unsigned next{};
    };
    std::unique_ptr<Image> composePage(int depth, int x, int y, bool rawParent, DecodeCache*, bool* regional) const;
    struct Source
    {
        const SurfaceRegion* region;
        std::unique_ptr<VirtualTexture> texture;
        std::vector<TileCoverage> footprint;
    };
    bool hasPage(int depth, int x, int y, bool inherit = false) const;
    std::shared_ptr<const SurfaceRegion> catalog;
    std::filesystem::path bodyHeights;
    RegionMap channel;
    RegionalSplits splits;
    struct MaterialNode
    {
        std::array<unsigned, 4> children{};
        unsigned head{};
        int firstDetail{ 32 };
    };
    std::vector<MaterialNode> materialNodes;
    struct Candidate
    {
        VirtualTexture* texture;
        const VirtualTexture::Tile* tile;
        unsigned next;
    };
    std::vector<Candidate> candidates;
    std::vector<Source> sources;
    std::vector<TileCoverage> coverage;
    int size{};
    int baseDepth{};
};
}
