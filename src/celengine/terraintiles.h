// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <bitset>
#include <future>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <celrender/sampledtexture.h>

#include "surfaceregions.h"
#include "virtualtex.h"
#include "terrainlod.h"

class Observer;
struct Surface;

namespace celestia::engine
{
std::unique_ptr<Image> loadHeightImage(const std::filesystem::path&, int expectedSide = 0);

inline unsigned packedHeight(const std::byte* pixel)
{
    return (std::to_integer<unsigned>(pixel[0]) << 8) | std::to_integer<unsigned>(pixel[1]);
}

// The level-zero image is always resident. Finer tiles form a rolling 4x4
// texture, so all patches sample the same filtered height at a shared edge.
class TerrainTiles final : public ResourceCacheBase
{
public:
    explicit TerrainTiles(std::unique_ptr<VirtualTexture>, std::shared_ptr<const SurfaceRegions> = {});
    ~TerrainTiles() override;
    std::unique_ptr<Image> loadBase();
    bool regionalHeights() const { return regions && !regions->sources.empty(); }
    struct Coverage
    {
        std::span<const int> base;
        int columns, pages, parent;
    };
    Coverage coverageFor(const TerrainView&) const;
    bool attach(ResourceSystem&);
    TerrainWindow window(float pixWidth, TerrainView&, int viewportSpan);
    float clearance(const TerrainBounds&, const Eigen::Vector3f& direction, float distance,
                    const Eigen::Vector3f& axes, float low, float high, float target) const;
    struct Bindings
    {
        const gpu::DataTexture* detail{};
        const gpu::DataTexture* parent{};
        Eigen::Vector4f tile{ Eigen::Vector4f::Zero() };
        Eigen::Vector4f parentTile{ Eigen::Vector4f::Zero() };
        int pages{}, parentPages{};
        float fade{};
        bool wide{};
        SurveyPages survey;
    };
    Bindings select(TerrainView&, bool deriveNormals, const Observer*, const Surface*);
    void selectWindow(TerrainView&, const Observer*, const Surface*);
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t) override {}

private:
    static constexpr int Blocks = 8;
    bool hasPage(int depth, int x, int y, bool inherit = false) const;
    const TerrainWindow& parentFor(const TerrainWindow&);
    using Peaks = std::array<float, Blocks * Blocks>;
    struct Page
    {
        std::unique_ptr<Image> image;
        TerrainRange range;
        Peaks peaks{};
        bool regional{};
    };
    struct Atlas
    {
        std::unique_ptr<gpu::DataTexture> map;
        TerrainWindow window;
        std::array<Peaks, 16> peaks{};
    };
    void request(int index, int level, int x, int y, const std::shared_ptr<SurfaceRegions::DecodeCache>&);
    void requestPages(TerrainWindow&, std::bitset<16> overlap);
    const gpu::DataTexture* updateWindow(TerrainWindow&);
    void advanceBlend();
    bool needsBlend() const;
    void startBlend(const Atlas&, bool reverse);
    void endBlend();
    void discardAtlas(Atlas&);
    std::unique_ptr<gpu::DataTexture> createAtlas(int columns = 4, int rows = 4) const;
    std::unique_ptr<gpu::DataTexture> tryCreateAtlas(int columns, int rows);
    bool promoteActive();

    std::unique_ptr<VirtualTexture> texture;
    std::shared_ptr<const SurfaceRegions> regions;
    std::vector<int> baseCoverage;
    std::optional<SurveyPages> separate;
    bool wide;
    std::vector<TileCoverage> coverage;
    ResourceSystem* system{ nullptr };
    std::array<std::future<Page>, 16> pages;
    TerrainRequest requested;
    int selectedLevel{};
    bool obsolete{};
    bool allocationFailed{};
    std::bitset<16> failedAtlasSizes;
    bool showingParent{};
    Atlas active, replacement, fallback;
    TerrainWindow cachedParent;
    std::vector<std::pair<float, const TileCoverage*>> surveys;
    std::array<int, 4> parentKey{};
    const Atlas* outgoing{};
    bool outgoingUsesParent{};
    std::uint64_t normalFrame{};
    std::uint64_t blendFrame{};
    int blendRemaining{};
    int fallbackColumns{}, fallbackRows{};
    std::array<int, 3> failedSurvey{};
    int size;
};
}
