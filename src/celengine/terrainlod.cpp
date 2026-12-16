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
    if (depth < level)
    {
        int span = 1 << (level - depth);
        int dx = (x - u * span + (2 << level)) % (2 << level);
        bool overlap = (dx < span || dx + 4 > (2 << level)) && y < (v + 1) * span && y + 4 > v * span;
        return overlap ? total : TerrainRange{};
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
        return total;
    return pages[dy * 4 + dx];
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

void
TerrainLOD::evaluate(const TerrainView& view, int index)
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
    range.include(detail);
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
    if (node.level == MaxLevel)
        return;

    // A wide patch can contain the eye in its bounding sphere even from
    // orbit. The radial gap is also a lower bound on viewing distance.
    float distance = std::max({1.0e-6f, eyeDistance - outer, (view.eye - center).norm() - radius});
    float step = span / Grid;
    float curvature = outer * step * step * 0.25f;
    // Stop refining relief at the source sampling density. Below that scale
    // bilinear interpolation adds no new terrain detail.
    int maxLevel = detail.valid() ? view.detail.maxLevel : static_cast<int>(view.bounds.levels.size());
    float relief = node.level < maxLevel
        ? (high - low) * 0.25f : 0.0f;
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
        if (node.previousChildren >= 0 && detail.valid() && node.level >= view.minLevel)
            error *= std::numbers::sqrt2_v<float>;
        queue.push_back({error, index});
        std::push_heap(queue.begin(), queue.end());
    }
}

bool
TerrainLOD::split(const TerrainView& view, int index)
{
    const Node node = nodes[index];
    if (node.children >= 0)
        return true;
    // Balance before committing a split. Running out of budget always leaves
    // complete parent coverage, including at the longitude wrap.
    for (int edge = 0; edge < 4; ++edge)
    {
        int other = neighbor(node, edge);
        if (other >= 0 && nodes[other].level < node.level && !split(view, other))
            return false;
    }
    if (nodes.size() + 4 > MaxNodes)
        return false;
    nodes[index].children = static_cast<int>(nodes.size());
    for (int i = 0; i < 4; ++i)
    {
        nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
        if (node.previousChildren >= 0)
            nodes.back().previousChildren = previous[node.previousChildren + i];
        evaluate(view, static_cast<int>(nodes.size()) - 1);
    }
    return true;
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
TerrainLOD::select(const TerrainView& view)
{
    nodes.clear();
    queue.clear();
    visible.clear();
    eyeDistance = view.eye.norm();
    horizon = view.horizonAngle(eyeDistance);
    nodes.push_back({0, 0, 0});
    nodes.push_back({1, 0, 0});
    if (!previous.empty())
    {
        nodes[0].previousChildren = previous[0];
        nodes[1].previousChildren = previous[1];
    }
    evaluate(view, 0);
    evaluate(view, 1);
    bool budgetLimited = false;
    while (!queue.empty())
    {
        std::pop_heap(queue.begin(), queue.end());
        int index = queue.back().index;
        queue.pop_back();
        auto start = nodes.size();
        if (!split(view, index))
        {
            // A failed split can leave a partial chain of balancing splits.
            // Those neighbors would flicker as the remaining budget varies.
            budgetLimited = true;
            if (nodes.size() != start)
            {
                nodes.resize(start);
                for (auto& node : nodes)
                    if (node.children >= static_cast<int>(start))
                        node.children = -1;
            }
            break;
        }
    }
    // Only the topology is needed to match patches on the next draw.
    previous.clear();
    if (view.detail.total.valid() && (budgetLimited || nodes.size() == MaxNodes))
    {
        static_assert(MaxNodes <= std::numeric_limits<std::int16_t>::max());
        previous.reserve(nodes.size());
        for (const auto& node : nodes)
            previous.push_back(static_cast<std::int16_t>(node.children));
    }
    for (const Node& node : nodes)
    {
        if (!node.visible || node.children >= 0)
            continue;
        int stitch = 0;
        for (int edge = 0; edge < 4; ++edge)
        {
            int other = neighbor(node, edge);
            if (other >= 0 && nodes[other].level < node.level)
                stitch |= 1 << edge;
        }
        visible.push_back({node.x, node.y, node.level, stitch});
    }
    return visible;
}
}
