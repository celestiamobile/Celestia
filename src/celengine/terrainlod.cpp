// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainlod.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include <celmath/frustum.h>
#include "terrain.h"

namespace celestia::engine
{
void
TerrainRequest::select(TerrainWindow& view, const Observer* eye, const Surface* body)
{
    // Split views and surfaces sharing a map compete for the atlas.
    // A moving camera's previous position must not override its request.
    auto last = std::exchange(*this, TerrainRequest{view, eye, body});
    if ((last.observer != eye || last.surface != body) &&
        last.window.level > 0 && last.window.address() < view.address())
        view = last.window;
}

bool
TerrainWindow::needsReplacement(const TerrainWindow& other) const
{
    // A replacement must not evict pages the current view can still reuse.
    if (total.valid() || level != other.level)
        return false;
    int dx = std::abs(x - other.x);
    return std::abs(y - other.y) < 4 && std::min(dx, (2 << level) - dx) < 4;
}

std::bitset<16>
TerrainWindow::reusePages(const TerrainWindow& old)
{
    std::bitset<16> overlap;
    if (level != old.level)
        return overlap;

    // Overlapping pages stay in the same physical atlas slot, including
    // when the window crosses the longitude seam.
    int cols = 2 << level;
    for (int i = 0; i < 16; ++i)
    {
        int dx = (x + i % 4 - old.x + cols) % cols;
        int dy = y + i / 4 - old.y;
        if (dx < 4 && dy >= 0 && dy < 4)
        {
            overlap.set(i);
            pages[i] = old.pages[dy * 4 + dx];
            total.include(pages[i]);
        }
    }
    return overlap;
}

TerrainRange
TerrainWindow::range(int depth, int u, int v) const
{
    if (!total.valid())
        return {};
    // Incoming relief can expand the range on every filtered page border.
    const auto envelope = anchored && pendingPages.any() ? TerrainRange{0, 255} : total;
    if (depth < level)
    {
        int span = 1 << (level - depth);
        int dx = (x - u * span + (2 << level)) % (2 << level);
        bool overlap = (dx < span || dx + 4 > (2 << level)) && y < (v + 1) * span && y + 4 > v * span;
        return overlap ? envelope : TerrainRange{};
    }
    int shift = depth - level;
    int dx = ((u >> shift) - x + (2 << level)) % (2 << level);
    int dy = (v >> shift) - y;
    if (dx >= 4 || dy < 0 || dy >= 4)
        return {};

    // An interior patch is at least one patch width from the page edge.
    // Beyond the source density or at a border, filtering may touch neighbors.
    int mask = (1 << shift) - 1;
    if (depth > maxLevel || (u & mask) == 0 || (u & mask) == mask ||
        (v & mask) == 0 || (v & mask) == mask)
        return envelope;
    int index = dy * 4 + dx;
    // Reserve room for incoming survey relief without charging permanent holes.
    return anchored && pendingPages[index] ? envelope : pages[index];
}

int
TerrainLOD::neighbor(const Node& node, int edge) const
{
    const int rows = 1 << node.level;
    int x = (node.x + (edge == 1) - (edge == 0) + 2 * rows) % (2 * rows);
    int y = node.y + (edge == 3) - (edge == 2);
    if (y < 0 || y >= rows)
        return -1;
    int index = x >> node.level;
    for (int bit = node.level - 1; bit >= 0 && nodes[index].children >= 0; --bit)
        index = nodes[index].children + ((x >> bit) & 1) + 2 * ((y >> bit) & 1);
    return index;
}

static bool
insideFinePages(const TerrainWindow& window, int level, int x, int y)
{
    // The central quartet extends at least half a tile from the eye.
    // Leave 1/8 tile for missing-neighbor blending on its outer edges.
    if (level < window.level + 2 || !window.pages[5].valid() || !window.pages[6].valid() ||
        !window.pages[9].valid() || !window.pages[10].valid())
        return false;
    int span = 1 << (level - window.level);
    int columns = 2 << level;
    int dx = (x - window.x * span + columns) % columns;
    int dy = y - window.y * span;
    float limit = 0.375f * span - 0.5f;
    return std::abs(dx + 0.5f - (1.5f + window.offsetX) * span) <= limit &&
           std::abs(dy + 0.5f - (1.5f + window.offsetY) * span) <= limit;
}

void
TerrainLOD::evaluate(const TerrainView& view, int index, bool retiring)
{
    auto& node = nodes[index];
    constexpr float pi = std::numbers::pi_v<float>;
    const float span = pi / static_cast<float>(1 << node.level);
    const float lat = pi * 0.5f - (node.y + 0.5f) * span;
    const float lon = (node.x + 0.5f) * span;
    const float c = std::cos(lat);
    const Eigen::Vector3f axis(c * std::cos(lon), std::sin(lat), -c * std::sin(lon));
    auto range = view.bounds.at(node.level, node.x, node.y);
    auto detail = view.detail.range(node.level, node.x, node.y);
    if (!detail.valid())
        node.morph = 0;
    range.include(detail);
    const auto localRange = range;
    int maxLevel = detail.valid() ? view.detail.maxLevel : static_cast<int>(view.bounds.levels.size());
    if (view.fallback)
    {
        auto coarse = view.fallback->range(node.level, node.x, node.y);
        // The full envelope is needed for culling, but distant peaks must
        // not drive flat fine pages past the parent sampling density.
        range.include(coarse);
        if (coarse.valid())
            maxLevel = std::max(maxLevel, view.fallback->maxLevel);
    }
    float scale = (view.high - view.low) / 255.0f;
    float low = view.low + scale * range.low;
    float high = view.low + scale * range.high;
    float inner = 1.0f + std::min(low, low / view.minAxis);
    float outer = 1.0f + std::max(high, high / view.minAxis);
    // The angular distance is bounded by the path length in lat/lon space.
    float maxCos = std::cos(std::max(0.0f, std::abs(lat) - span * 0.5f));
    float angle = span * 0.5f * std::sqrt(1.0f + maxCos * maxCos);
    float footprint = outer * angle + 2.0e-6f;
    float halfHeight = (outer - inner) * 0.5f;
    float radius = footprint + halfHeight;
    Eigen::Vector3f center = axis * ((inner + outer) * 0.5f);
    // At high zoom the height interval can dwarf the patch footprint.
    // Project the radial segment onto each plane instead of inflating
    // the patch sideways by the entire elevation range.
    using Plane = math::FrustumPlane;
    for (auto side : {Plane::Bottom, Plane::Top, Plane::Left, Plane::Right, Plane::Near, Plane::Far})
    {
        const auto& plane = view.frustum.plane(side);
        float extent = footprint + halfHeight * std::abs(plane.normal().dot(axis));
        if (plane.signedDistance(center) < -extent)
            return;
    }

    // Both the eye and the highest point can see beyond the datum horizon.
    // Only reject patches behind the guaranteed opaque inner sphere.
    float limit = horizon + angle;
    if (limit < pi && axis.dot(view.eye) < eyeDistance * std::cos(limit))
        return;

    node.visible = true;
    if (retiring || node.level == MaxLevel)
        return;

    // A wide patch can contain the eye in its bounding sphere even from
    // orbit. The radial gap is also a lower bound on viewing distance.
    float distance = std::max({1.0e-6f, eyeDistance - outer, (view.eye - center).norm() - radius});
    if (view.fallback && localRange.high < range.high && insideFinePages(view.detail, node.level, node.x, node.y))
    {
        float localHigh = view.low + scale * localRange.high;
        distance = std::max(distance, eyeDistance - (1.0f + std::max(localHigh, localHigh / view.minAxis)));
    }
    float step = span / Grid;
    float curvature = outer * step * step * 0.25f;
    // Stop refining relief at the source sampling density. Below that scale
    // bilinear interpolation adds no new terrain detail.
    float relief = node.level < maxLevel
        ? (high - low) * 0.25f : 0.0f;
    // Resolve the narrow page fade with at least 64 grid steps per fine tile,
    // even if both the fine page and the base are flat.
    if (view.fallback && node.level >= std::max(view.fallback->maxLevel, view.detail.level + 2) &&
        node.level < maxLevel)
        relief = (localRange.high - localRange.low) * scale * 0.25f;
    float error = std::max(curvature, relief) / (distance * view.pixelSize);
    // Flat patches still need to resolve material tiles, but wait for the
    // first height page before requesting imagery that may be occluded.
    if (node.level < view.materialLevel && (!view.detail.pending || view.detail.total.valid()))
        error = std::max(error, span / (256.0f * distance * view.pixelSize));
    if (node.level < view.minLevel)
        error = 1.0e20f / (node.level + 1);
    if (error > 0.75f)
    {
        // At the patch limit, avoid trading visible splits for nearly equal
        // candidates. Only bias priority, never the refinement threshold.
        if (surveys.front().prioritizePrevious && node.previousChildren >= 0 && !node.wasMerging &&
            detail.valid() && node.level >= view.minLevel)
            error *= std::numbers::sqrt2_v<float>;
        // A fixed survey shares page ranges across many patches. At wide
        // angles their errors are nearly tied; finish one layer at a time.
        bool grouped = detail.valid() && surveyLevel < MaxLevel;
        auto& candidates = grouped ? surveyQueue : queue;
        int layer = grouped && surveyLevel >= 0 && node.level >= surveyLevel ? node.level : -1;
        candidates.push_back({error, index, layer});
        std::push_heap(candidates.begin(), candidates.end());
    }
}

bool
TerrainLOD::split(const TerrainView& view, int index)
{
    const Node node = nodes[index];
    if (node.children >= 0)
        return true;
    // A finer grid inherits the parent's even vertices at full height.
    // Finish their transition first, including for balancing splits.
    if (node.level >= view.minLevel && node.morph != 0)
        return true;
    // Balance before committing a split. Running out of budget always leaves
    // complete parent coverage, including at the longitude wrap.
    for (int edge = 0; edge < 4; ++edge)
    {
        int other = neighbor(node, edge);
        if (other < 0)
            continue;
        if (nodes[other].level < node.level)
        {
            if (!split(view, other))
                return false;
            other = neighbor(node, edge);
            if (nodes[other].level < node.level)
                return true;
        }
        // Keep any balancing work, but don't expose a finer edge until
        // the equal neighbor (possibly just created above) has settled.
        if (node.previousChildren < 0 && node.level >= view.minLevel && nodes[other].morph != 0)
            return true;
    }
    // Moving odd vertices trace two additional shadow rays. Stagger large
    // bursts without cutting short transitions that have already started.
    const bool start = morphSurvey && node.wasLeaf && node.level >= view.detail.level &&
                       view.detail.range(node.level, node.x, node.y).valid();
    if (start && view.shadows && node.level >= view.minLevel && startedSplits >= MaxTransitionGroups)
        return true;
    if (nodes.size() + 4 > MaxNodes)
        return false;
    if (start)
        ++startedSplits;
    nodes[index].children = static_cast<std::int16_t>(nodes.size());
    for (int i = 0; i < 4; ++i)
    {
        nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
        auto& child = nodes.back();
        if (node.previousChildren >= 0)
        {
            const auto& old = surveys.front().previous[node.previousChildren + i];
            child.previousChildren = old.children;
            child.wasLeaf = old.visible && old.children < 0;
            child.wasMerging = old.children >= 0 && old.morph != 0;
            // Keep culled siblings in step in case the split reverses.
            if (morphSurvey && old.children < 0 && old.morph > 0)
                child.morph = old.morph - 1;
        }
        else if (start)
            child.morph = 7;
        evaluate(view, static_cast<int>(nodes.size()) - 1);
    }
    return true;
}

void
TerrainLOD::easeMerges(const TerrainView& view)
{
    // Keep retiring geometry out of selection. Each quartet replaces one
    // visible leaf and must fit the remaining draw budget.
    const auto end = nodes.size();
    auto leaves = std::count_if(nodes.begin(), nodes.end(), [](const Node& n)
    {
        return n.visible && n.children < 0;
    });
    const auto& previous = surveys.front().previous;
    for (std::size_t index = 0; index < end && nodes.size() < end + 4 * MaxTransitionGroups; ++index)
    {
        const auto node = nodes[index];
        if (!node.visible || node.children >= 0 || node.previousChildren < 0 || node.level < view.detail.level)
            continue;
        const auto children = previous.begin() + node.previousChildren;
        // A missing page can reset only some of the siblings. Never pull
        // the others back toward fine detail to start a common transition.
        auto incompatible = [morph = children->morph](const PreviousNode& n)
        {
            return n.children >= 0 || n.morph != morph;
        };
        if (children->morph == 7 || std::any_of(children, children + 4, incompatible) ||
            std::none_of(children, children + 4, [](const PreviousNode& n) { return n.visible; }))
            continue;
        // A retiring child cannot stitch across two levels or expose a
        // neighboring edge that hasn't finished refining.
        bool compatible = true;
        for (int edge = 0; compatible && edge < 4; ++edge)
        {
            int other = neighbor(node, edge);
            if (other >= 0 && (nodes[other].level < node.level ||
                               (nodes[other].children < 0 && nodes[other].morph != 0)))
                compatible = false;
        }
        if (!compatible)
            continue;
        const auto weight = static_cast<std::uint8_t>(children->morph + 1);
        const auto first = nodes.size();
        int visibleChildren = 0;
        for (int i = 0; i < 4; ++i)
        {
            nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
            nodes.back().morph = weight;
            evaluate(view, static_cast<int>(first) + i, true);
            // Missing coverage resets the weight and prevents reversal.
            if (nodes.back().morph == 0)
            {
                compatible = false;
                break;
            }
            visibleChildren += nodes.back().visible;
        }
        if (!compatible || leaves + visibleChildren - 1 > MaxLeaves)
        {
            nodes.resize(first);
            continue;
        }
        nodes[index].children = static_cast<std::int16_t>(first);
        nodes[index].morph = weight;
        leaves += visibleChildren - 1;
    }
}

bool
TerrainLOD::refine(const TerrainView& view, std::vector<Candidate>& candidates, int layer, std::size_t limit)
{
    const auto rollback = nodes.size();
    const int previousStarts = startedSplits;
    if (layer >= 0)
    {
        // Each unresolved patch needs four children, even before balancing.
        auto required = rollback;
        for (const auto& candidate : candidates)
        {
            if (candidate.layer == layer && nodes[candidate.index].children < 0)
                required += 4;
            if (required > limit)
                return false;
        }
        // Balancing can still reject the layer. Preserve its candidates
        // only when the camera can use a partial layer instead.
        if (view.preferredDepth > view.detail.handoffLevel())
            savedQueue = candidates;
    }
    do
    {
        std::pop_heap(candidates.begin(), candidates.end());
        int index = candidates.back().index;
        candidates.pop_back();
        if (nodes[index].children >= 0)
            continue;
        if (nodes.size() + 4 > limit || !split(view, index) || nodes.size() > limit)
        {
            if (layer >= 0 && view.preferredDepth > view.detail.handoffLevel())
                candidates.swap(savedQueue);
            if (nodes.size() == rollback)
                return false;
            nodes.resize(rollback);
            startedSplits = previousStarts;
            for (auto& node : nodes)
                if (node.children >= static_cast<int>(rollback))
                    node.children = -1;
            // Discard background candidates created by balancing this split.
            std::erase_if(queue, [rollback](const Candidate& c) { return c.index >= static_cast<int>(rollback); });
            std::make_heap(queue.begin(), queue.end());
            return false;
        }
    } while (layer >= 0 && nodes.size() < groupedBudget && !candidates.empty() && candidates.front().layer <= layer);
    return true;
}

void
TerrainLOD::releaseSurvey()
{
    surveyLevel = -1;
    for (auto& candidate : surveyQueue)
        candidate.layer = -1;
    std::make_heap(surveyQueue.begin(), surveyQueue.end());
}

float
TerrainView::horizonAngle(float eyeDistance) const
{
    // Allow for the chord of a root grid cell, including its diagonal.
    const float opaque = (1.0f + std::min(0.0f, low / minAxis)) * 0.99f;
    const float outer = 1.0f + std::max(0.0f, high / minAxis);
    return eyeDistance <= opaque ? std::numbers::pi_v<float>
        : std::acos(opaque / eyeDistance) + std::acos(opaque / outer);
}

const std::vector<TerrainPatch>&
TerrainLOD::select(const TerrainView& view, const Observer* observer, const Surface* surface)
{
    nodes.clear();
    queue.clear();
    surveyQueue.clear();
    visible.clear();
    startedSplits = 0;
    eyeDistance = view.eye.norm();
    horizon = view.horizonAngle(eyeDistance);
    // Retain compact topology per split view, never mesh copies.
    auto& survey = surveys.front();
    auto matches = [&](const SurveyHistory& entry)
    {
        return entry.observer == observer && entry.surface == surface && entry.bounds == &view.bounds;
    };
    if (!matches(survey))
    {
        auto it = std::find_if(surveys.begin(), surveys.end(), matches);
        if (it == surveys.end())
        {
            it = surveys.end() - 1;
            *it = {observer, surface, &view.bounds};
        }
        std::rotate(surveys.begin(), it, it + 1);
    }
    // Atlas arbitration may bind another observer's window. Compare the
    // actual bound depth with this camera's fit, never the other camera's.
    const bool retained = survey.address == view.detail.address();
    // First release unused capacity, then phase out the layer-first ordering
    // itself so distant patches do not all lose refinement on the same frame.
    float transition = (view.preferredDepth - view.detail.handoffLevel()) / TransitionWidth;
    const bool fixedSurvey = view.detail.anchored && view.detail.total.valid();
    const bool wholeLayers = fixedSurvey && transition < 2.0f;
    groupedBudget = transition > 1.0f && wholeLayers
        ? static_cast<std::size_t>(MaxNodes * (2.0f - transition)) : MaxNodes + 1;
    // Only the base material grid is mandatory. A change of preferred
    // imagery resolution must not turn a rejected layer into ordinary splits.
    surveyLevel = wholeLayers ? std::max(view.detail.level, view.minLevel) : MaxLevel;
    if (!wholeLayers || !retained)
        survey.limit = MaxLevel;
    // A cut across the handoff or half a survey tile needs the new mesh
    // immediately, even when a lateral jump leaves zoom unchanged.
    const float halfTile = std::numbers::pi_v<float> * 0.5f / (1 << view.detail.level);
    // The distance estimate can vanish at the highest elevation. Ignore a
    // depth jump only within one finest patch, and never across a zoom cut.
    const float handoff = view.detail.handoffLevel() + 2.0f * TransitionWidth;
    const float patchSpan = std::numbers::pi_v<float> / (1 << view.detail.maxLevel);
    const float movement2 = (view.eye - survey.eye).squaredNorm();
    const bool steadyScale = std::max(view.pixelSize, survey.pixelSize) <
                             std::numbers::sqrt2_v<float> * std::min(view.pixelSize, survey.pixelSize);
    const bool continuousDepth = std::abs(view.preferredDepth - survey.preferredDepth) < 2.0f * TransitionWidth ||
                                 (steadyScale && movement2 < patchSpan * patchSpan &&
                                  std::min(view.preferredDepth, survey.preferredDepth) >= handoff);
    const bool finerSurvey = survey.address[0] >= view.detail.handoffLevel() &&
                             survey.address[0] < view.detail.level;
    morphSurvey = (retained || finerSurvey) && fixedSurvey && continuousDepth && movement2 < halfTile * halfTile;
    survey.eye = view.eye;
    survey.preferredDepth = view.preferredDepth;
    survey.pixelSize = view.pixelSize;
    survey.address = view.detail.address();
    auto& previous = survey.previous;
    nodes.push_back({0, 0, 0});
    nodes.push_back({1, 0, 0});
    if (!previous.empty())
    {
        nodes[0].previousChildren = previous[0].children;
        nodes[1].previousChildren = previous[1].children;
    }
    evaluate(view, 0);
    evaluate(view, 1);
    bool budgetLimited = false;
    std::size_t deferred = 0;
    std::size_t surveyBudget = MaxNodes;
    while (!queue.empty() || (surveyBudget > 0 && !surveyQueue.empty()))
    {
        if (surveyLevel >= 0 && nodes.size() >= groupedBudget)
            releaseSurvey();
        // Compare the next survey layer with ordinary terrain by projected
        // error. Once started, finish the layer before spending more elsewhere.
        bool takeSurvey = surveyBudget > 0 && !surveyQueue.empty() &&
                          (queue.empty() || surveyQueue.front().error >= queue.front().error);
        auto& candidates = takeSurvey ? surveyQueue : queue;
        // A balancing split may already have resolved the highest error.
        const int index = candidates.front().index;
        int layer = nodes[index].children < 0 ? candidates.front().layer : -1;
        const auto start = nodes.size();
        auto limit = takeSurvey ? std::min<std::size_t>(MaxNodes, start + surveyBudget) : MaxNodes;
        // A higher-priority split waiting for a morph will need its quartet
        // shortly. Don't lend those slots to new, short-lived refinements.
        if (start < MaxNodes && start + deferred + 4 > MaxNodes && nodes[index].previousChildren < 0)
        {
            std::pop_heap(candidates.begin(), candidates.end());
            candidates.pop_back();
            budgetLimited = true;
            continue;
        }
        if (layer >= survey.limit)
            limit = MaxNodes * 7 / 8;
        if (refine(view, candidates, layer, limit))
        {
            if (!wholeLayers && morphSurvey && nodes[index].children < 0)
                deferred += 4;
            if (takeSurvey && surveyLevel < 0)
                surveyBudget -= nodes.size() - start;
            // Keep the recovery margin until the rejected layer actually fits.
            if (layer >= survey.limit)
                survey.limit = MaxLevel;
            continue;
        }
        budgetLimited = true;
        if (!takeSurvey)
            break;

        surveyBudget = 0;
        if (layer < 0)
            continue;
        survey.limit = layer;

        // Release spare budget gradually by error, including descendants.
        if (transition > 0.0f)
        {
            surveyBudget = static_cast<std::size_t>((MaxNodes - nodes.size()) * std::min(transition, 1.0f));
            releaseSurvey();
        }
    }
    survey.prioritizePrevious = budgetLimited || nodes.size() == MaxNodes;
    // Preserve complete wide layers without shadows. In adaptive views a
    // budget-driven merge can move the silhouette even without shadow rays.
    if (morphSurvey && (view.shadows || !wholeLayers))
        easeMerges(view);
    previous.clear();
    if (view.detail.total.valid() && (survey.prioritizePrevious || view.detail.anchored))
    {
        static_assert(MaxNodes + 4 * MaxTransitionGroups <= std::numeric_limits<std::int16_t>::max());
        previous.reserve(nodes.size());
        for (const auto& node : nodes)
            previous.push_back({node.children, node.morph, node.visible});
    }
    for (const Node& node : nodes)
    {
        if (!node.visible || node.children >= 0)
            continue;
        int stitch = 0;
        unsigned int morph = node.morph;
        for (int edge = 0; edge < 4; ++edge)
        {
            int other = neighbor(node, edge);
            if (other < 0)
                continue;
            if (nodes[other].level < node.level)
                stitch |= 1 << edge;
            else if (nodes[other].children < 0)
            {
                // Equal neighbors share the younger edge. Against finer
                // neighbors the coarse edge must already be at full detail.
                unsigned int weight = std::max(node.morph, nodes[other].morph);
                morph |= weight << (3 * (edge + 1));
            }
        }
        visible.push_back({node.x, node.y, node.level, stitch, morph});
    }
    return visible;
}
}
