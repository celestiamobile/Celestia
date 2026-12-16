// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <vector>

#include <Eigen/Core>

class Observer;
struct Surface;

namespace celestia::math { class Frustum; }

namespace celestia::engine
{
struct TerrainBounds;

struct TerrainRange
{
    std::uint8_t low{ 255 }, high{ 0 };
    bool valid() const { return low <= high; }
    void include(TerrainRange other)
    {
        low = std::min(low, other.low);
        high = std::max(high, other.high);
    }
};

struct TerrainWindow
{
    int level{ 0 };
    int x{}, y{};
    int maxLevel{};
    float offsetX{}, offsetY{};
    TerrainRange total{};
    std::array<TerrainRange, 16> pages{};
    bool pending{ false };

    auto address() const { return std::array{level, x, y}; }
    bool needsReplacement(const TerrainWindow&) const;
    std::bitset<16> reusePages(const TerrainWindow&);
    TerrainRange range(int depth, int u, int v) const;
};

struct TerrainRequest
{
    TerrainWindow window;
    const Observer* observer{};
    const Surface* surface{};

    void select(TerrainWindow&, const Observer*, const Surface*);
};

struct TerrainView
{
    const TerrainBounds& bounds;
    const math::Frustum& frustum;
    Eigen::Vector3f eye;
    float pixelSize;
    float low;
    float high;
    int minLevel;
    float minAxis{ 1.0f };
    TerrainWindow detail{};
    int materialLevel{ 0 };
    bool shadows{ false };

    float horizonAngle(float eyeDistance) const;
};

struct TerrainPatch
{
    int x, y, level;
    // Left, right, top, bottom. An odd boundary vertex collapses onto the
    // preceding even one when the corresponding neighbor is one level coarser.
    int stitch;
};

class TerrainLOD
{
public:
    static constexpr int Grid = 16;
    static constexpr int MaxLeaves = 1536;
    static constexpr int MaxLevel = 17; // 512 samples per level-12 height tile

    const std::vector<TerrainPatch>& select(const TerrainView&);
    void clearHistory() { previous.clear(); }

private:
    static constexpr int MaxNodes = 2 + 4 * ((MaxLeaves - 2) / 3);
    struct Node
    {
        int x, y, level;
        int children{ -1 };
        bool visible{ false };
        std::int16_t previousChildren{ -1 };
    };
    struct Candidate
    {
        float error;
        int index;
        bool operator<(const Candidate& rhs) const { return error < rhs.error; }
    };

    int neighbor(const Node&, int edge) const;
    void evaluate(const TerrainView&, int);
    bool split(const TerrainView&, int);

    std::vector<Node> nodes;
    std::vector<std::int16_t> previous;
    std::vector<Candidate> queue;
    std::vector<TerrainPatch> visible;
    float eyeDistance;
    float horizon;
};
}
