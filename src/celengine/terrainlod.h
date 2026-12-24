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
class SurfaceRegions;

struct TerrainRange
{
    // In 8-bit sample units; regional composites retain fractional steps.
    float low{ 255 }, high{ 0 };
    bool valid() const { return low <= high; }
    void include(TerrainRange other)
    {
        low = std::min(low, other.low);
        high = std::max(high, other.high);
    }
};

struct TerrainWindow
{
    static constexpr float LevelHysteresis = 0.05f;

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
    std::bitset<16> regionalPages{};
    bool casterOnly{};
    int cameraX{ -1 }, cameraY{};
    std::uint16_t cameraPages{};

    void useCameraOrigin()
    {
        if (cameraX >= 0)
        {
            x = cameraX;
            y = cameraY;
        }
    }

    int handoffLevel() const { return level - parentLevels; }
    auto address() const { return std::array{level, x, y}; }
    auto cameraAddress() const { return cameraX < 0 ? address() : std::array{level, cameraX, cameraY}; }
    void prioritizeCamera(const TerrainWindow& active)
    {
        if (address() != active.address() && cameraAddress() != active.cameraAddress())
            useCameraOrigin();
    }
    bool hasCasterDetail() const { return total.valid() && (casterOnly || address() != cameraAddress()); }
    bool casterPage(int index) const;
    bool containsCasterPage(int depth, int u, int v) const;
    TerrainWindow cameraWindow() const;
    int pageIndex(int depth, int u, int v) const;
    bool needsReplacement(const TerrainWindow&) const;
    std::bitset<16> reusePages(const TerrainWindow&);
    TerrainRange range(int depth, int u, int v) const;
};

// Tiles that one level of a map occupies, with longitude unwrapped across the seam.
struct TileCoverage
{
    int left{}, right{}, top{}, bottom{ -1 };
    int count{};
    bool missingParent{};
    std::uint16_t occupied{};
    void add(int x, int y, int columns, bool parent);
    bool fits() const { return bottom >= 0 && right - left < 4 && bottom - top < 4; }
    bool covers(const TileCoverage& coarse, int scale, int columns) const;
    // The window that holds all of a level.
    static TerrainWindow window(const std::vector<TileCoverage>&, int depth, int maxLevel);
};

struct TerrainRequest
{
    struct Candidate
    {
        TerrainWindow window;
        const Observer* observer{};
        const Surface* surface{};
    };
    Candidate current, previous;
    std::uint64_t frame{};
    std::uint64_t conflictFrame{};

    void select(TerrainWindow&, const Observer*, const Surface*, std::uint64_t displayFrame,
                std::uint64_t previousFrame);
};

// Ancestors of occupied regional base pages (base split is at most four).
struct RegionalSplits
{
    std::bitset<170> nodes;
    static int index(int level, int x, int y)
    {
        return 2 * ((1 << (2 * level)) - 1) / 3 + (y << (level + 1)) + x;
    }
    bool required(int level, int x, int y) const
    {
        return level < 4 && nodes[index(level, x, y)];
    }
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
    RegionalSplits regional{};
    std::array<const SurfaceRegions*, 3> materials{};
    std::array<int, 3> regionalLevels{};
    int regionalLevel(int depth, int x, int y) const;
    std::uint64_t displayFrame{};
    std::uint64_t previousFrame{};
    // Eye-relative unit ellipsoid to the Sun's orthographic clip volume.
    const Eigen::Matrix4f* shadowClip{};
    float shadowPixelSize{};
    Eigen::Vector2f shadowFocus{Eigen::Vector2f::Zero()};
    float shadowMagnification{1.0f};

    // Level zero is the base height image. A rolling window without a
    // resident parent has no stable grid for interpolation.
    int morphLevel() const
    {
        if (fallback)
            return fallback->level;
        if (detail.level == 0 && high > low)
            return 0;
        return detail.anchored && detail.total.valid() ? detail.level : -1;
    }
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
    bool casts{}, nearCaster{};
};

class TerrainLOD
{
public:
    static constexpr int Grid = 16;
    static constexpr int MaxLeaves = 1536;
    static constexpr int MaxLevel = 17; // 512 samples per level-12 height tile

    const std::vector<TerrainPatch>& select(const TerrainView&, const Observer* = nullptr, const Surface* = nullptr);
    const std::vector<TerrainPatch>& casters() const { return shadowPatches; }

private:
    static constexpr int MaxNodes = 2 + 4 * ((MaxLeaves - 2) / 3);
    static constexpr int MaxTransitionGroups = 32;
    static constexpr std::uint8_t MergeDelay = 8; // One full transition
    static constexpr std::uint8_t PartialLayerDelay = 5 * MergeDelay; // Split and four neighbors
    static constexpr std::uint8_t SettlingDelay = 8 * MergeDelay;
    static constexpr float TransitionWidth = 0.25f;
    enum class MorphMode : std::uint8_t { Disabled, ContinueOnly, Full };
    enum class MergeGrace : std::uint8_t { Disabled, Transition, Settling, PartialLayer };

    struct Node
    {
        int x, y, level;
        std::int16_t children{ -1 };
        std::int16_t previousChildren{ -1 };
        bool visible{ false };
        std::uint8_t morph{};
        bool startMorph{};
        std::uint8_t mergeAge{};
        bool casterOnly{};
        bool casts{}, nearCaster{};
    };
    struct PreviousNode
    {
        std::int16_t children;
        std::uint8_t morph; // Internal nodes store the merge age instead.
        bool visible : 1;
        bool supportsFiner : 1;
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
        bool shadows{};
        float resumeDepth{};
        std::int16_t finestGroups{};
        std::int16_t pendingMerges{};
        int gridLevel{ -1 };
        int handoffLevel{};
        std::uint64_t frame{};
        std::vector<PreviousNode> previous{};
    };

    int neighbor(int current, int edge) const;
    void collect(std::vector<TerrainPatch>&, bool rememberEdges);
    void evaluate(const TerrainView&, int, bool retiring = false, bool casterPass = false);
    bool split(const TerrainView&, int, std::size_t limit, bool balancing, bool casterOnly);
    bool finishingSplit(const Node&) const;
    bool canRetainChildren(const TerrainView&, int index, bool hold) const;
    bool shouldDelayMerge(const TerrainView&, const Node&, MergeGrace) const;
    int easeMerges(const TerrainView&, MergeGrace);
    void releaseSurvey();
    bool refine(const TerrainView&, std::vector<Candidate>&, int layer, std::size_t limit);

    std::vector<Node> nodes;
    std::vector<Candidate> queue;
    std::vector<Candidate> surveyQueue;
    std::vector<Candidate> savedQueue;
    std::vector<TerrainPatch> visible;
    std::vector<TerrainPatch> shadowPatches;
    std::array<SurveyHistory, 16> surveys{};
    int surveyLevel{};
    std::size_t groupedBudget{};
    MorphMode morphMode{ MorphMode::Disabled };
    bool steadyScale{};
    int startedSplits{};
    float eyeDistance;
    float horizon;
};
}
