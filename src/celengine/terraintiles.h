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
    TerrainWindow window(float pixWidth, const TerrainView&, int viewportSpan) const;
    void bind(TerrainWindow&, CelestiaGLProgram&, const Observer*, const Surface*);
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t) override {}

private:
    struct Page
    {
        std::unique_ptr<Image> image;
        TerrainRange range;
    };
    struct Atlas
    {
        unsigned int id{};
        TerrainWindow window;
    };
    void request(int index, int level, int x, int y);
    void startWindow(TerrainWindow, std::bitset<16> overlap);
    unsigned int createAtlas() const;

    std::unique_ptr<VirtualTexture> texture;
    struct Coverage
    {
        int left{}, right{}, top{}, bottom{ -1 };
        int count{};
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
    Atlas active, replacement;
    int size;
};
}
