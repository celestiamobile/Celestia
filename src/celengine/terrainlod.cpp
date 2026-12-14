// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainlod.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <celmath/frustum.h>
#include "terrain.h"

namespace celestia::engine
{
bool
TerrainWindow::contains(int depth, int u, int v) const
{
    if (level == 0)
        return false;
    if (depth < level)
    {
        int span = 1 << (level - depth);
        int dx = (x - u * span + (2 << level)) % (2 << level);
        return (dx < span || dx + 4 > (2 << level)) && y < (v + 1) * span && y + 4 > v * span;
    }
    int dx = ((u >> (depth - level)) - x + (2 << level)) % (2 << level);
    int dy = (v >> (depth - level)) - y;
    return dx < 4 && dy >= 0 && dy < 4;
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
    // The atlas filter can cross tile borders. Include the resident window's
    // extrema as well as the base, but don't refine for pending pages.
    bool detail = view.detail.low <= view.detail.high && view.detail.contains(node.level, node.x, node.y);
    if (detail)
    {
        range.low = std::min(range.low, view.detail.low);
        range.high = std::max(range.high, view.detail.high);
    }
    float scale = (view.high - view.low) / 255.0f;
    float low = view.low + scale * range.low;
    float high = view.low + scale * range.high;
    float inner = 1.0f + std::min(low, low / view.minAxis);
    float outer = 1.0f + std::max(high, high / view.minAxis);
    // The angular distance is bounded by the path length in lat/lon space.
    float maxCos = std::cos(std::max(0.0f, std::abs(lat) - span * 0.5f));
    float angle = span * 0.5f * std::sqrt(1.0f + maxCos * maxCos);
    float radius = outer * angle + (outer - inner) * 0.5f + 2.0e-6f;
    Eigen::Vector3f center = axis * ((inner + outer) * 0.5f);
    if (view.frustum.testSphere(center, radius) == math::FrustumAspect::Outside)
        return;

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
    int maxLevel = detail ? view.detail.maxLevel : static_cast<int>(view.bounds.levels.size());
    float relief = node.level < maxLevel
        ? (high - low) * 0.25f : 0.0f;
    float error = std::max(curvature, relief) / (distance * view.pixelSize);
    if (node.level < view.minLevel)
        error = 1.0e20f / (node.level + 1);
    if (error > 0.75f)
    {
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
    constexpr int maxNodes = 2 + 4 * ((MaxLeaves - 2) / 3);
    if (nodes.size() + 4 > maxNodes)
        return false;
    nodes[index].children = static_cast<int>(nodes.size());
    for (int i = 0; i < 4; ++i)
    {
        nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
        evaluate(view, static_cast<int>(nodes.size()) - 1);
    }
    return true;
}

const std::vector<TerrainPatch>&
TerrainLOD::select(const TerrainView& view)
{
    nodes.clear();
    queue.clear();
    visible.clear();
    eyeDistance = view.eye.norm();
    // Allow for the chord of a root grid cell, including its diagonal.
    const float opaque = (1.0f + std::min(0.0f, view.low / view.minAxis)) * 0.99f;
    const float outer = 1.0f + std::max(0.0f, view.high / view.minAxis);
    horizon = eyeDistance <= opaque ? std::numbers::pi_v<float>
        : std::acos(opaque / eyeDistance) + std::acos(opaque / outer);
    nodes.push_back({0, 0, 0});
    nodes.push_back({1, 0, 0});
    evaluate(view, 0);
    evaluate(view, 1);
    while (!queue.empty())
    {
        std::pop_heap(queue.begin(), queue.end());
        int index = queue.back().index;
        queue.pop_back();
        if (!split(view, index))
            break;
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
