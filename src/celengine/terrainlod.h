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
    bool anchored{ false };
    int parentLevels{};
    std::bitset<16> pendingPages{};

    int handoffLevel() const { return level - parentLevels; }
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
    float preferredDepth{};
    const TerrainWindow* fallback{};

    float horizonAngle(float eyeDistance) const;
};

struct TerrainPatch
{
    int x, y, level;
    // Left, right, top, bottom. An odd boundary vertex collapses onto the
    // preceding even one when the corresponding neighbor is one level coarser.
    int stitch;
    // Remaining eighths of parent interpolation: interior, then the four edges.
    unsigned int morph{};
};

class TerrainLOD
{
public:
    static constexpr int Grid = 16;
    static constexpr int MaxLeaves = 1536;
    static constexpr int MaxLevel = 17; // 512 samples per level-12 height tile

    const std::vector<TerrainPatch>& select(const TerrainView&, const Observer* = nullptr, const Surface* = nullptr);

private:
    static constexpr int MaxNodes = 2 + 4 * ((MaxLeaves - 2) / 3);
    static constexpr int MaxTransitionGroups = 32;
    static constexpr float TransitionWidth = 0.25f;
    struct Node
    {
        int x, y, level;
        std::int16_t children{ -1 };
        std::int16_t previousChildren{ -1 };
        bool visible{ false };
        std::uint8_t morph{};
        bool wasLeaf{};
        bool wasMerging{};
    };
    struct PreviousNode
    {
        std::int16_t children;
        std::uint8_t morph;
        bool visible;
    };
    struct Candidate
    {
        float error;
        int index;
        int layer;
        bool operator<(const Candidate& rhs) const
        {
            return layer == rhs.layer ? error < rhs.error : layer > rhs.layer;
        }
    };
    struct SurveyHistory
    {
        const Observer* observer{};
        const Surface* surface{};
        const TerrainBounds* bounds{};
        std::array<int, 3> address{};
        int limit{ MaxLevel };
        float preferredDepth{};
        float pixelSize{};
        Eigen::Vector3f eye{ Eigen::Vector3f::Zero() };
        bool prioritizePrevious{};
        std::vector<PreviousNode> previous{};
    };

    int neighbor(const Node&, int edge) const;
    void evaluate(const TerrainView&, int, bool retiring = false);
    bool split(const TerrainView&, int);
    void easeMerges(const TerrainView&);
    void releaseSurvey();
    bool refine(const TerrainView&, std::vector<Candidate>&, int layer, std::size_t limit);

    std::vector<Node> nodes;
    std::vector<Candidate> queue;
    std::vector<Candidate> surveyQueue;
    std::vector<Candidate> savedQueue;
    std::vector<TerrainPatch> visible;
    std::array<SurveyHistory, 16> surveys{};
    int surveyLevel{};
    std::size_t groupedBudget{};
    bool morphSurvey{};
    int startedSplits{};
    float eyeDistance;
    float horizon;
};
}
