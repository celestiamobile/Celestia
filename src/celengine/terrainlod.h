// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <Eigen/Core>

namespace celestia::math { class Frustum; }

namespace celestia::engine
{
struct TerrainBounds;

struct TerrainWindow
{
    int level{ 0 };
    int x{}, y{};
    int maxLevel{};
    float offsetX{}, offsetY{};
    std::uint8_t low{ 255 }, high{ 0 };

    bool contains(int depth, int u, int v) const;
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
    static constexpr int MaxLevel = 15;

    const std::vector<TerrainPatch>& select(const TerrainView&);

private:
    struct Node
    {
        int x, y, level;
        int children{ -1 };
        bool visible{ false };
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
    std::vector<Candidate> queue;
    std::vector<TerrainPatch> visible;
    float eyeDistance;
    float horizon;
};
}
