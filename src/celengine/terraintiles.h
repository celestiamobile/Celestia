// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <future>
#include <memory>
#include <vector>

#include "virtualtex.h"
#include "terrainlod.h"

class CelestiaGLProgram;
class Observer;
struct Surface;

namespace celestia::engine
{
std::unique_ptr<Image> loadHeightImage(const std::filesystem::path&);

// The level-zero image is always resident. Finer tiles form a rolling 4x4
// texture, so all patches sample the same filtered height at a shared edge.
class TerrainTiles final : public ResourceCacheBase
{
public:
    explicit TerrainTiles(std::unique_ptr<VirtualTexture>);
    ~TerrainTiles() override;
    std::unique_ptr<Image> loadBase() const;
    bool attach(ResourceSystem&);
    TerrainWindow window(float pixWidth, TerrainView&, int viewportSpan) const;
    float clearance(const TerrainBounds&, const Eigen::Vector3f& direction, float distance,
                    const Eigen::Vector3f& axes, float low, float high, float target) const;
    void bind(TerrainView&, CelestiaGLProgram&, const Observer*, const Surface*);
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t) override {}

private:
    static constexpr int Blocks = 8;
    using Peaks = std::array<std::uint8_t, Blocks * Blocks>;
    struct Page
    {
        std::unique_ptr<Image> image;
        TerrainRange range;
        Peaks peaks{};
    };
    struct Atlas
    {
        unsigned int id{};
        TerrainWindow window;
        std::array<Peaks, 16> peaks{};
    };
    void request(int index, int level, int x, int y);
    void requestPages(TerrainWindow&, std::bitset<16> overlap);
    unsigned int updateWindow(TerrainWindow&);
    void advanceBlend();
    bool needsBlend() const;
    void startBlend(const Atlas&, bool reverse);
    void endBlend();
    void discardAtlas(Atlas&);
    TerrainWindow surveyWindow(int depth, int maxLevel) const;
    unsigned int createAtlas(int columns = 4, int rows = 4) const;

    std::unique_ptr<VirtualTexture> texture;
    struct Coverage
    {
        int left{}, right{}, top{}, bottom{ -1 };
        int count{};
        bool missingParent{};
        bool fits() const { return bottom >= 0 && right - left < 4 && bottom - top < 4; }
        bool covers(const Coverage& coarse, int scale, int columns) const;
    };
    std::vector<Coverage> coverage;
    ResourceSystem* system{ nullptr };
    std::array<std::future<Page>, 16> pages;
    TerrainRequest requested;
    int selectedLevel{};
    bool obsolete{};
    bool allocationFailed{};
    bool showingParent{};
    Atlas active, replacement, fallback;
    const Atlas* outgoing{};
    std::uint64_t normalFrame{};
    std::uint64_t blendFrame{};
    int blendRemaining{};
    int fallbackColumns{}, fallbackRows{};
    int size;
};
}
