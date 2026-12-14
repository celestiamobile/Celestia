// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <future>
#include <memory>

#include "virtualtex.h"
#include "terrainlod.h"

class CelestiaGLProgram;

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
    TerrainWindow window(float pixWidth, const Eigen::Vector3f& eye, int viewportSpan) const;
    void bind(TerrainWindow&, CelestiaGLProgram&);
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t) override {}

private:
    struct Page
    {
        std::unique_ptr<Image> image;
        TerrainRange range;
    };
    struct Slot
    {
        int level{}, x{}, y{};
        TerrainRange range;
        std::future<Page> pending;
    };
    bool request(Slot&, int level, int x, int y);

    std::unique_ptr<VirtualTexture> texture;
    ResourceSystem* system{ nullptr };
    std::array<Slot, 16> slots;
    std::array<bool, 16> wanted{};
    std::array<std::uint8_t, 16> uploadOrder{};
    TerrainWindow requested;
    TerrainWindow displayed;
    Eigen::Matrix4f displayedWeights;
    int size;
    unsigned int atlas{ 0 };
};
}
