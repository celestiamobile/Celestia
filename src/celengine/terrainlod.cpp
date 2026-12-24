// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainlod.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

#include <celmath/frustum.h>
#include "terrain.h"

namespace celestia::engine
{
void
TerrainRequest::select(TerrainWindow& view, const Observer* eye, const Surface* body,
                       std::uint64_t displayFrame, std::uint64_t previousFrame)
{
    auto preferred = [](const TerrainWindow& a, const TerrainWindow& b)
    {
        if (a.casterOnly != b.casterOnly)
            return !a.casterOnly;
        if (a.cameraAddress() != b.cameraAddress())
            return a.cameraAddress() < b.cameraAddress();
        const int columns = 2 << a.level;
        int westA = (a.cameraAddress()[1] - a.x + columns) % columns;
        int westB = (b.cameraAddress()[1] - b.x + columns) % columns;
        return westA != westB ? westA > westB : a.y < b.y;
    };
    // Keep the group's best raw request separate from the selection carried
    // over from another camera. Otherwise a departed view could win forever.
    if (frame != displayFrame)
    {
        previous = frame == previousFrame ? current : Candidate{};
        current = {view, eye, body};
        frame = displayFrame;
    }
    else
    {
        auto& best = current.window;
        if (!view.casterOnly && !best.casterOnly && view.cameraAddress() == best.cameraAddress() &&
            view.cameraPages == best.cameraPages && view.address() != best.address())
        {
            // With identical required pages, the westernmost and northernmost
            // origins can be combined without moving any camera page out.
            int top = std::min(view.y, best.y);
            if (preferred(view, best))
                best = view;
            best.y = top;
            current.observer = nullptr;
        }
        else
        {
            if (!view.casterOnly && !best.casterOnly &&
                (view.cameraAddress() != best.cameraAddress() || view.cameraPages != best.cameraPages))
                conflictFrame = displayFrame;
            if (preferred(view, best))
                current = {view, eye, body};
        }
    }

    if (previous.observer == eye && previous.surface == body)
        previous.window.level = 0;
    const auto& selected = previous.window.level > 0 && preferred(previous.window, current.window)
                         ? previous.window : current.window;
    // The pages are shared, but each eye centers its own rolling fade.
    if (selected.address() != view.address() || selected.cameraAddress() != view.cameraAddress() ||
        selected.casterOnly != view.casterOnly)
        view = selected;
    // Wait for one complete display before starting a caster-only upload:
    // a later eye may still need the shared decode queue for visible pages.
    if (view.casterOnly && !previous.window.casterOnly)
    {
        view = {};
        return;
    }
    // Keep the raw requests above. A competing camera must not cause the
    // first eye to reload optional pages at the start of every frame.
    if (conflictFrame != 0 && (conflictFrame == displayFrame || conflictFrame == previousFrame))
        view.useCameraOrigin();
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
    for (int i = 0; i < 16; ++i)
    {
        int u = x + i % 4;
        int v = y + i / 4;
        int source = old.pageIndex(level, u, v);
        if (source < 0)
            continue;
        overlap.set(i);
        pages[i] = old.pages[source];
        pendingPages[i] = old.pendingPages[source];
        regionalPages[i] = old.regionalPages[source];
        total.include(pages[i]);
    }
    return overlap;
}

TerrainWindow
TerrainWindow::cameraWindow() const
{
    if (casterOnly)
        return {};
    if (address() == cameraAddress())
        return *this;

    // Keep every overlapping page, including those used by another eye.
    auto camera = *this;
    camera.useCameraOrigin();
    camera.total = {};
    camera.pages = {};
    camera.pendingPages.reset();
    camera.regionalPages.reset();
    camera.reusePages(*this);
    camera.pending = camera.pendingPages.any();
    return camera;
}

bool
TerrainWindow::casterPage(int index) const
{
    const int columns = 2 << level;
    const int row = y + index / 4;
    return pages[index].valid() && (casterOnly || (cameraX >= 0 &&
        ((x + index % 4 - cameraX + columns) % columns >= 4 || row < cameraY || row >= cameraY + 4)));
}

bool
TerrainWindow::containsCasterPage(int depth, int u, int v) const
{
    if (!hasCasterDetail())
        return false;
    const int columns = 2 << level;
    const int shift = std::max(0, level - depth);
    u >>= std::max(0, depth - level);
    v >>= std::max(0, depth - level);
    for (int i = 0; i < 16; ++i)
    {
        if (!casterPage(i))
            continue;
        int col = (x + i % 4) % columns;
        int row = y + i / 4;
        if ((col >> shift) == u && (row >> shift) == v)
            return true;
    }
    return false;
}

int
TerrainWindow::pageIndex(int depth, int u, int v) const
{
    if (depth < level)
        return -1;
    int shift = depth - level;
    int dx = ((u >> shift) - x + (2 << level)) % (2 << level);
    int dy = (v >> shift) - y;
    return dx < 4 && dy >= 0 && dy < 4 ? dy * 4 + dx : -1;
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
    int index = pageIndex(depth, u, v);
    if (index < 0)
        return {};

    // An interior patch is at least one patch width from the page edge.
    // Beyond the source density or at a border, filtering may touch neighbors.
    int mask = (1 << (depth - level)) - 1;
    if (depth > maxLevel || (u & mask) == 0 || (u & mask) == mask ||
        (v & mask) == 0 || (v & mask) == mask)
        return envelope;
    // Reserve room for incoming survey relief without charging permanent holes.
    return anchored && pendingPages[index] ? envelope : pages[index];
}

int
TerrainLOD::neighbor(int current, int edge) const
{
    const auto& node = nodes[current];
    // Siblings are contiguous in row-major order.
    if (node.level > 0 && ((edge < 2 ? node.x : node.y) & 1) != (edge & 1))
        return current + (edge & 1 ? 1 : -1) * (edge < 2 ? 1 : 2);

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
TerrainLOD::evaluate(const TerrainView& view, int index, bool retiring, bool casterPass)
{
    auto& node = nodes[index];
    node.casterOnly = false;
    constexpr float pi = std::numbers::pi_v<float>;
    const float span = pi / static_cast<float>(1 << node.level);
    const float lat = pi * 0.5f - (node.y + 0.5f) * span;
    const float lon = (node.x + 0.5f) * span;
    const float c = std::cos(lat);
    const Eigen::Vector3f axis(c * std::cos(lon), std::sin(lat), -c * std::sin(lon));
    auto range = view.bounds.at(node.level, node.x, node.y);
    auto detail = view.detail.range(node.level, node.x, node.y);
    auto coarse = view.fallback ? view.fallback->range(node.level, node.x, node.y) : TerrainRange{};
    const bool hasCoverage = detail.valid() || coarse.valid();
    if (!casterPass && !hasCoverage && (node.startMorph || node.morph != 0))
    {
        // Fade ordinary terrain outside the survey, but let it catch up
        // immediately after a zoom cut. Missing pages cannot interpolate.
        const auto& grid = view.fallback ? *view.fallback : view.detail;
        if (!steadyScale || (grid.level > 0 && grid.pageIndex(node.level, node.x, node.y) >= 0))
        {
            node.morph = 0;
            node.startMorph = false;
        }
    }
    else if (node.level < surveys.front().gridLevel)
        node.startMorph = false;
    range.include(detail);
    const auto localRange = range;
    int maxLevel = detail.valid() ? view.detail.maxLevel : view.bounds.levelCount();
    // Finish in-flight splits on their existing schedule, not out of the merge budget.
    if (detail.valid() && node.level + 1 == maxLevel && surveys.front().resumeDepth > 0.0f && !finishingSplit(node))
        --maxLevel;
    if (coarse.valid())
    {
        // The full envelope is needed for culling, but distant peaks must
        // not drive flat fine pages past the parent sampling density.
        range.include(coarse);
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
        {
            node.casterOnly = true;
            break;
        }
    }

    // Both the eye and the highest point can see beyond the datum horizon.
    // Only reject patches behind the guaranteed opaque inner sphere.
    float limit = horizon + angle;
    if (limit < pi && axis.dot(view.eye) < eyeDistance * std::cos(limit))
        node.casterOnly = true;
    const bool receiver = !node.casterOnly;
    if (node.casterOnly && !casterPass)
        return;
    node.casterOnly = casterPass;

    // Extend the same balanced tree beyond the camera. A ridge outside the
    // image can cast onto it, but must not trigger material tile requests.
    node.casts = view.shadowClip != nullptr;
    float casterPixel = view.shadowPixelSize;
    if (node.casts)
    {
        const auto& clip = *view.shadowClip;
        node.nearCaster = view.shadowMagnification > 1.0f;
        for (int i = 0; i < 3; ++i)
        {
            const auto row = clip.row(i).head<3>();
            float extent = footprint * row.norm() + halfHeight * std::abs(row.dot(axis));
            float p = row.dot(center - view.eye) + clip(i, 3);
            if (std::abs(p) > 1.0f + extent)
            {
                node.casts = node.nearCaster = false;
                break;
            }
            if (i < 2 && std::abs(p - view.shadowFocus[i]) > 1.0f / view.shadowMagnification + extent)
                node.nearCaster = false;
        }
        if (node.nearCaster)
            casterPixel /= view.shadowMagnification;
    }
    if (node.casterOnly && !node.casts)
        return;

    node.visible = true;
    if (retiring || node.level == MaxLevel)
        return;
    if (casterPass && receiver && !view.detail.containsCasterPage(node.level, node.x, node.y))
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
    float pixel = node.casterOnly ? casterPixel : distance * view.pixelSize;
    float error = std::max(curvature, relief) / pixel;
    // Flat patches still need to resolve material tiles, but wait for the
    // first height page before requesting imagery that may be occluded.
    if (!node.casterOnly && (!view.detail.pending || view.detail.total.valid()))
    {
        // Only walk the regional tile trees when imagery can affect the split queue.
        float materialError = span / (256.0f * distance * view.pixelSize);
        if (materialError > error && materialError > 0.75f &&
            (node.level < view.materialLevel ||
             (node.level < std::max({view.regionalLevels[0], view.regionalLevels[1], view.regionalLevels[2]}) &&
              node.level < view.regionalLevel(node.level, node.x, node.y))))
            error = materialError;
    }
    if (!node.casterOnly && (node.level < view.minLevel || view.regional.required(node.level, node.x, node.y)))
        error = 1.0e20f / (node.level + 1);
    if (error > 0.75f)
    {
        // A split halves grid spacing. During continuous motion retain it
        // until a competing patch gains a full level, including parent-only
        // terrain. Never bias the refinement threshold itself.
        if (!node.casterOnly && surveys.front().prioritizePrevious && node.previousChildren >= 0 && node.mergeAge < MergeDelay &&
            (hasCoverage || surveys.front().gridLevel == 0) && node.level >= view.minLevel)
            error *= morphMode == MorphMode::Full ? 2.0f : std::numbers::sqrt2_v<float>;
        // A fixed survey shares page ranges across many patches. At wide
        // angles their errors are nearly tied; finish one layer at a time.
        bool grouped = !node.casterOnly && detail.valid() && surveyLevel < MaxLevel;
        auto& candidates = grouped ? surveyQueue : queue;
        int layer = grouped && surveyLevel >= 0 && node.level >= surveyLevel ? node.level : -1;
        candidates.push_back({error, index, layer});
        std::push_heap(candidates.begin(), candidates.end());
    }
}

bool
TerrainLOD::split(const TerrainView& view, int index, std::size_t limit, bool balancing, bool casterOnly)
{
    const Node node = nodes[index];
    if (node.children >= 0)
        return true;
    // Keep receiver geometry identical unless balancing a separate survey.
    if (casterOnly && !node.casterOnly && !view.detail.hasCasterDetail())
        return true;
    // A finer grid inherits the parent's even vertices at full height.
    // Finish their transition first, including for balancing splits.
    if (node.level >= view.minLevel && node.morph != 0)
        return true;
    // A balancing morph needs room for the split waiting on it. Check
    // again after recursion, which may have used the remaining quartet.
    const bool reserve = balancing && node.startMorph;
    const auto required = reserve ? 8u : 4u;
    const bool canDefer = reserve && surveyLevel == MaxLevel;
    if (nodes.size() + required > limit)
        return canDefer;
    // Balance before committing a split. Running out of budget always leaves
    // complete parent coverage, including at the longitude wrap.
    for (int edge = 0; edge < 4; ++edge)
    {
        int other = neighbor(index, edge);
        if (other < 0)
            continue;
        if (nodes[other].level < node.level)
        {
            if (!split(view, other, limit, true, casterOnly))
                return false;
            other = neighbor(index, edge);
            if (nodes[other].level < node.level)
                return true;
        }
        // Keep any balancing work, but don't expose a finer edge until
        // the equal neighbor (possibly just created above) has settled.
        if (node.previousChildren < 0 && node.level >= view.minLevel && nodes[other].morph != 0)
            return true;
    }
    // Moving odd vertices need two extra samples in every depth pass.
    if (node.startMorph && view.shadows && node.level >= view.minLevel && startedSplits >= MaxTransitionGroups)
        return true;
    if (nodes.size() + required > limit)
        return canDefer;
    if (node.startMorph)
        ++startedSplits;
    const auto& survey = surveys.front();
    bool resume = morphMode != MorphMode::Disabled;
    if (resume && view.shadows && !survey.shadows && node.previousChildren >= 0)
    {
        // An inherited split adds depth work when lighting changes.
        const auto siblings = std::span(survey.previous).subspan(node.previousChildren, 4);
        if (std::any_of(siblings.begin(), siblings.end(), [](const auto& p) { return p.children < 0 && p.morph > 1; }))
        {
            resume = startedSplits < MaxTransitionGroups;
            if (resume)
                ++startedSplits;
            else if (node.level >= view.minLevel &&
                     std::all_of(siblings.begin(), siblings.end(), [](const auto& p) { return p.children < 0 && p.morph > 4; }))
                return true; // Still closer to the parent grid; defer rather than snap to full detail.
        }
    }
    nodes[index].children = static_cast<std::int16_t>(nodes.size());
    for (int i = 0; i < 4; ++i)
    {
        nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
        auto& child = nodes.back();
        if (node.previousChildren >= 0)
        {
            const auto& old = survey.previous[node.previousChildren + i];
            child.previousChildren = old.children;
            if (old.children >= 0)
                child.mergeAge = old.morph;
            else
            {
                child.startMorph = morphMode == MorphMode::Full && old.visible && child.level >= view.minLevel;
                // Keep culled siblings in step in case the split reverses.
                if (resume && old.morph > 0)
                    child.morph = old.morph - 1;
            }
        }
        else if (node.startMorph)
            child.morph = 7;
        evaluate(view, static_cast<int>(nodes.size()) - 1, false, casterOnly);
    }
    return true;
}

bool
TerrainLOD::finishingSplit(const Node& node) const
{
    // A merge marks its parent settled; a displaced split only borrows a slot.
    if (node.previousChildren < 0 || node.mergeAge == SettlingDelay)
        return false;
    const auto& child = surveys.front().previous[node.previousChildren];
    return child.children < 0 && child.morph != 0;
}

bool
TerrainLOD::canRetainChildren(const TerrainView& view, int index, bool hold) const
{
    const auto& node = nodes[index];
    // A zoom cut also releases stationary intermediate grids outside the survey.
    const bool belowGrid = !hold && node.level < surveys.front().gridLevel;
    if (belowGrid || !steadyScale)
    {
        const bool covered = view.detail.range(node.level, node.x, node.y).valid() ||
                             (view.fallback && view.fallback->range(node.level, node.x, node.y).valid());
        if (covered ? belowGrid : !steadyScale)
            return false;
    }

    // Only drawn edges need stitching. A culled neighbor may have lost
    // its balancing split while the visible children still need to fade.
    for (int edge = 0; edge < 4; ++edge)
    {
        int other = neighbor(index, edge);
        if (other >= 0 && nodes[other].visible &&
            (nodes[other].level < node.level || (nodes[other].children < 0 && nodes[other].morph != 0)))
            return false;
    }
    return true;
}

bool
TerrainLOD::shouldDelayMerge(const TerrainView& view, const Node& node, MergeGrace grace) const
{
    if (surveys.front().resumeDepth > 0.0f && node.level + 1 == view.detail.maxLevel &&
        view.detail.range(node.level, node.x, node.y).valid())
        return finishingSplit(node);
    // Adaptive surveys can displace a split through multiple rounds of
    // balancing. A partial layer only needs to settle its local neighbors.
    if (grace == MergeGrace::Settling)
        return node.mergeAge < SettlingDelay;
    if (grace == MergeGrace::PartialLayer)
        return node.mergeAge < PartialLayerDelay &&
               node.level >= std::max(view.detail.level, view.minLevel) &&
               view.detail.range(node.level, node.x, node.y).valid();

    return grace == MergeGrace::Transition && node.mergeAge < MergeDelay;
}

int
TerrainLOD::easeMerges(const TerrainView& view, MergeGrace grace)
{
    // Keep retiring geometry out of selection. Each quartet replaces one
    // visible leaf and must fit the remaining draw budget.
    const auto end = nodes.size();
    auto leaves = std::count_if(nodes.begin(), nodes.end(), [](const Node& n)
    {
        return n.visible && n.children < 0;
    });
    const auto& survey = surveys.front();
    // Reserve slots for fades already in progress, including descendants
    // visited after their newly eligible neighbors.
    constexpr auto maxQuartets = (MaxNodes - 2) / 4 + MaxTransitionGroups;
    // On activation, inherited splits and merges start tracing extra rays
    // together. Do not give deferred splits a second slot as merges.
    int transitionLimit = view.shadows ? MaxTransitionGroups : maxQuartets;
    if (view.shadows && !survey.shadows)
        transitionLimit = std::max(0, transitionLimit - startedSplits);
    int reserved = std::min<int>(transitionLimit, survey.pendingMerges);
    int available = transitionLimit - reserved;
    int pending = 0;
    struct DeferredMerge
    {
        std::uint16_t index : 15;
        std::uint16_t wait : 1;
    };
    // Each deferred parent owns a distinct quartet in the previous tree.
    std::array<DeferredMerge, maxQuartets> waiting;
    std::size_t count = 0;
    std::size_t next = 0;
    std::size_t retry = 0;
    while ((next < nodes.size() || retry < count) && nodes.size() < MaxNodes + 4 * MaxTransitionGroups)
    {
        const bool revisiting = next == nodes.size();
        const auto deferred = revisiting ? waiting[retry++] : DeferredMerge{};
        const std::size_t index = revisiting ? deferred.index : next++;
        const auto node = nodes[index];
        if (!node.visible || node.children >= 0 || node.previousChildren < 0)
            continue;
        const auto children = std::span(survey.previous).subspan(node.previousChildren, 4);
        // Retire from the finest level out. Keep the intermediate grid
        // stationary while descendants or finer neighbors still rely on it.
        bool hold = false;
        bool wasVisible = false;
        bool sameMorph = true;
        for (const auto& child : children)
        {
            hold |= child.children >= 0 || child.supportsFiner;
            wasVisible |= child.visible;
            sameMorph &= child.morph == children[0].morph;
        }
        if (!wasVisible)
            continue;
        const auto previousWeight = children[0].morph;
        if (morphMode == MorphMode::ContinueOnly && (hold || previousWeight == 0))
            continue;
        const bool wait = revisiting ? deferred.wait :
                          index < end && shouldDelayMerge(view, node, grace);
        // Weight 7 is both the first draw of a split and the last draw
        // of a merge. Only the former can still have a grace period.
        // Missing pages can reset individual siblings. Don't restart
        // mismatched fades just to make them finish together.
        if (!hold && (!sameMorph || (!wait && previousWeight == 7)))
            continue;
        // Give in-progress fades, including descendants of held grids,
        // first use of the remaining node and visible-leaf capacity.
        if (!hold && previousWeight == 0 && (wait || available == 0) &&
            survey.pendingMerges && !revisiting)
        {
            waiting[count++] = {static_cast<std::uint16_t>(index), wait};
            continue;
        }
        if (!canRetainChildren(view, static_cast<int>(index), hold))
            continue;
        // A balancing split can temporarily displace another split. Finish
        // refining while it waits, without reserving any selection budget.
        std::uint8_t weight = 0;
        const bool continuing = node.mergeAge != 0 && previousWeight != 0;
        int& slots = continuing ? reserved : available;
        if (!hold)
            weight = wait ? std::max(0, previousWeight - 1) : previousWeight + 1;
        bool finishSplit = false;
        if (weight != 0 && slots == 0)
        {
            // Shadow activation can leave more inherited merges than slots.
            // Settle excess merges at the nearer endpoint.
            if ((continuing || !survey.shadows) && previousWeight >= 4)
                continue;
            // A base split already casting shadows can finish on its
            // original schedule before requesting a merge slot.
            finishSplit = survey.shadows && !continuing && previousWeight != 0;
            if (finishSplit && survey.gridLevel != 0)
                continue;
            weight = finishSplit ? previousWeight - 1 : 0;
        }
        const auto first = nodes.size();
        bool compatible = true;
        int visibleChildren = 0;
        for (int i = 0; i < 4; ++i)
        {
            nodes.push_back({node.x * 2 + i % 2, node.y * 2 + i / 2, node.level + 1});
            nodes.back().morph = weight;
            nodes.back().previousChildren = children[i].children;
            if (children[i].children >= 0)
                nodes.back().mergeAge = children[i].morph;
            evaluate(view, static_cast<int>(first) + i, true);
            if (weight != 0 && nodes.back().morph == 0)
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
        leaves += visibleChildren - 1;
        if (finishSplit)
            continue;
        // A displaced split needs a nonzero age to reclaim its reserved
        // slot. Start its grace period only when it reaches full detail.
        if (wait && !hold && previousWeight != 0)
            nodes[index].morph = weight != 0;
        else
            nodes[index].morph = wait ? node.mergeAge + !hold : SettlingDelay;
        if (weight != 0)
        {
            --slots;
            if (weight < 7)
                ++pending;
        }
    }
    return pending;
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
        if (nodes.size() + 4 > limit || !split(view, index, limit, false, nodes[index].casterOnly))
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
TerrainLOD::select(const TerrainView& input, const Observer* observer, const Surface* surface)
{
    // Offscreen surveys must not change the camera's height range or morph grid.
    auto view = input;
    view.detail = input.detail.cameraWindow();
    if (input.detail.casterOnly)
        view.fallback = nullptr;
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
    if (survey.frame != view.displayFrame && survey.frame != view.previousFrame)
        survey = {observer, surface, &view.bounds};
    survey.frame = view.displayFrame;
    // Atlas arbitration may bind another observer's window. Compare the
    // actual bound depth with this camera's fit, never the other camera's.
    const bool retained = survey.address == view.detail.address();
    // First release unused capacity, then phase out the layer-first ordering
    // itself so distant patches do not all lose refinement on the same frame.
    float transition = (view.preferredDepth - view.detail.handoffLevel()) / TransitionWidth;
    const int gridLevel = view.morphLevel();
    const bool fixedSurvey = view.detail.anchored && gridLevel > 0;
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
    const float patchSpan = std::numbers::pi_v<float> / (1 << std::min(view.detail.maxLevel, MaxLevel));
    const float movement2 = (view.eye - survey.eye).squaredNorm();
    steadyScale = std::max(view.pixelSize, survey.pixelSize) <
                  std::numbers::sqrt2_v<float> * std::min(view.pixelSize, survey.pixelSize);
    const bool continuousDepth = std::abs(view.preferredDepth - survey.preferredDepth) < 2.0f * TransitionWidth ||
                                 (steadyScale && movement2 < patchSpan * patchSpan &&
                                  std::min(view.preferredDepth, survey.preferredDepth) >= handoff);
    const bool finerSurvey = survey.address[0] >= view.detail.handoffLevel() &&
                             survey.address[0] < view.detail.level;
    // The parent grid stays fixed across scrolling, changes in detail
    // resolution and zooming out to display the parent on its own.
    const bool compatibleGrid = (gridLevel >= 0 && gridLevel == survey.gridLevel) ||
                                (fixedSurvey && finerSurvey);
    const bool growing = view.preferredDepth >= survey.preferredDepth;
    bool continuous = continuousDepth && movement2 < halfTile * halfTile;
    if (gridLevel == 0)
    {
        // Base images have no survey depth. Test motion against the gap
        // to the local height envelope, not the planet-wide relief range.
        const int level = view.bounds.levelCount() - 1;
        const int cells = 1 << level;
        const float scale = cells / std::numbers::pi_v<float>;
        int x = static_cast<int>(std::floor(std::atan2(-view.eye.z(), view.eye.x()) * scale));
        float lat = std::atan2(view.eye.y(), std::hypot(view.eye.x(), view.eye.z()));
        int y = static_cast<int>(cells * 0.5f - lat * scale);
        auto range = view.bounds.at(level, x & (2 * cells - 1), std::clamp(y, 0, cells - 1));
        float step = (view.high - view.low) / 255.0f;
        float high = view.low + step * range.high;
        float outer = 1.0f + std::max(high, high / view.minAxis);
        const float previousDistance = survey.eye.norm();
        // A rough cell's ceiling is not a surface crossing. Keep motion
        // within one height sample continuous on either side of it.
        float tolerance = range.high == range.low ? 0.0f : step;
        float gap = std::max({1.0e-6f, 2.0f * tolerance, eyeDistance - outer});
        // Use the same curvature threshold as evaluate() for lateral motion.
        // A single height cell can span many mesh patches near the surface.
        float patchSpan2 = 3.0f * Grid * Grid * view.pixelSize * gap;
        if (view.materialLevel > 0)
        {
            // Material refinement stops at the tile level or the projected
            // texel threshold, whichever is coarser.
            float tile = std::numbers::pi_v<float> / (1 << std::min(view.materialLevel, MaxLevel));
            float span = std::max(tile, 0.75f * 256.0f * view.pixelSize * gap);
            patchSpan2 = std::min(patchSpan2, span * span);
        }
        continuous = steadyScale && std::abs(previousDistance - eyeDistance) < gap * 0.5f &&
                     movement2 < std::max(gap * gap, patchSpan2) * 0.25f;
        if (!continuous)
            survey.previous.clear();
    }
    morphMode = MorphMode::Disabled;
    if (continuous && compatibleGrid)
        morphMode = MorphMode::Full;
    else if (continuous && fixedSurvey && gridLevel < survey.gridLevel && gridLevel >= survey.handoffLevel)
        morphMode = survey.resumeDepth > 0.0f && !wholeLayers && gridLevel + 1 == survey.gridLevel
            ? MorphMode::Full : MorphMode::ContinueOnly;

    // Estimate how long the finest grid needs to retire before the next
    // atlas downgrade. Shadow passes limit how many groups can fade together.
    if (!fixedSurvey || !retained || !continuous || !steadyScale || view.detail.parentLevels == 0 ||
        view.detail.maxLevel <= std::max(view.minLevel, view.materialLevel))
        survey.resumeDepth = 0.0f;
    else if (survey.resumeDepth > 0.0f)
    {
        // Don't restart the layer when the camera pauses or a batch finishes.
        survey.resumeDepth = std::min(survey.resumeDepth, view.preferredDepth + 2 * TerrainWindow::LevelHysteresis);
        if (view.preferredDepth >= survey.resumeDepth)
            survey.resumeDepth = 0.0f;
    }
    else if (!growing && survey.finestGroups > 0)
    {
        const int batches = view.shadows ? (survey.finestGroups + MaxTransitionGroups - 1) / MaxTransitionGroups : 1;
        const float lead = (survey.preferredDepth - view.preferredDepth) * batches * MergeDelay;
        if (view.preferredDepth < gridLevel + std::min(lead, 1.0f - TransitionWidth))
            survey.resumeDepth = view.preferredDepth + 2 * TerrainWindow::LevelHysteresis;
    }
    survey.eye = view.eye;
    survey.preferredDepth = view.preferredDepth;
    survey.pixelSize = view.pixelSize;
    survey.address = view.detail.address();
    survey.gridLevel = gridLevel;
    survey.handoffLevel = view.detail.handoffLevel();
    auto& previous = survey.previous;
    for (int x = 0; x < 2; ++x)
    {
        nodes.push_back({x, 0, 0});
        if (previous.empty())
            continue;
        auto& root = nodes.back();
        const auto& old = previous[x];
        root.previousChildren = old.children;
        if (old.children >= 0)
            root.mergeAge = old.morph;
        else
            root.startMorph = morphMode == MorphMode::Full && old.visible && view.minLevel == 0;
    }
    evaluate(view, 0);
    evaluate(view, 1);
    bool budgetLimited = false;
    // Don't spend the retiring children on new splits before easeMerges().
    std::size_t deferred = survey.resumeDepth > 0.0f ? 4 * survey.finestGroups : 0;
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
        // New splits and their balancing neighbors must leave room for
        // higher-priority splits waiting on a morph. Keep existing splits eligible.
        if (deferred != 0 && nodes[index].previousChildren < 0 && start < MaxNodes)
        {
            if (start + deferred + 4 > limit)
            {
                std::pop_heap(candidates.begin(), candidates.end());
                candidates.pop_back();
                budgetLimited = true;
                continue;
            }
            limit -= deferred;
        }
        if (layer >= survey.limit)
            limit = MaxNodes * 7 / 8;
        if (refine(view, candidates, layer, limit))
        {
            if (!wholeLayers && morphMode == MorphMode::Full && nodes[index].children < 0)
                deferred += 4;
            if (takeSurvey && surveyLevel < 0)
                surveyBudget -= nodes.size() - start;
            // Keep the recovery margin until the rejected layer actually fits.
            if (layer >= survey.limit)
                survey.limit = MaxLevel;
            continue;
        }
        budgetLimited = true;
        if (!takeSurvey && limit < MaxNodes)
        {
            // A new split and its balancing chain did not fit together.
            // Leave the remaining slots for existing splits, not smaller
            // new requests further down the queue.
            deferred = MaxNodes - start;
            continue;
        }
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
    // budget-driven merge can move the silhouette even without shadows.
    const bool ease = morphMode == MorphMode::ContinueOnly ||
                      (morphMode == MorphMode::Full && (view.shadows || !wholeLayers));
    // Don't extend the wait if the camera crosses a finest patch in less
    // than one transition. Retaining those grids crowds out active fades.
    const bool settling = fixedSurvey && movement2 * MergeDelay * MergeDelay < patchSpan * patchSpan;
    auto grace = MergeGrace::Disabled;
    if (budgetLimited && !wholeLayers)
        grace = settling ? MergeGrace::Settling : MergeGrace::Transition;
    else if (budgetLimited && settling && (transition >= 1.0f || (transition > 0.0f && growing)))
    {
        // A growing partial layer can still lose a slot for a frame.
        grace = MergeGrace::PartialLayer;
    }
    survey.pendingMerges = ease ? easeMerges(view, grace) : 0;
    survey.shadows = view.shadows;
    survey.finestGroups = 0;
    previous.clear();
    if (gridLevel >= 0 || (survey.prioritizePrevious && view.detail.total.valid()))
    {
        static_assert(MaxNodes + 4 * MaxTransitionGroups <= std::numeric_limits<std::int16_t>::max());
        previous.reserve(nodes.size());
        for (const auto& node : nodes)
        {
            previous.push_back({node.children, node.morph, node.visible, false});
            if (view.detail.parentLevels > 0 && node.children >= 0 && node.level + 1 == view.detail.maxLevel &&
                view.detail.range(node.level, node.x, node.y).valid())
                ++survey.finestGroups;
        }
    }
    collect(visible, gridLevel >= 0);
    shadowPatches.clear();
    if (input.shadowClip)
    {
        // Freeze the camera mesh first. A coarse leaf crossing the frustum
        // can contain a narrow offscreen survey missed by its camera grid.
        queue.clear();
        for (int i = 0; i < static_cast<int>(nodes.size()); ++i)
        {
            auto& node = nodes[i];
            if (node.children >= 0)
                continue;
            node.previousChildren = -1;
            node.startMorph = false;
            if (node.casterOnly || input.detail.containsCasterPage(node.level, node.x, node.y))
                evaluate(input, i, false, true);
        }
        // Leave a bounded allowance for ridges even during camera merges.
        constexpr auto casterLimit = MaxNodes + 4 * MaxTransitionGroups + MaxNodes / 8;
        static_assert(casterLimit <= std::numeric_limits<std::int16_t>::max());
        while (!queue.empty() && nodes.size() < casterLimit)
            if (!refine(input, queue, -1, casterLimit))
                break;
        collect(shadowPatches, false);
    }
    return visible;
}

void
TerrainLOD::collect(std::vector<TerrainPatch>& patches, bool rememberEdges)
{
    for (int index = 0; index < static_cast<int>(nodes.size()); ++index)
    {
        const auto& node = nodes[index];
        if (!node.visible || node.children >= 0)
            continue;
        int stitch = 0;
        unsigned int morph = node.morph;
        for (int edge = 0; edge < 4; ++edge)
        {
            int other = neighbor(index, edge);
            if (other < 0)
                continue;
            if (nodes[other].level < node.level)
            {
                stitch |= 1 << edge;
                if (rememberEdges)
                    surveys.front().previous[other].supportsFiner = true;
            }
            else if (nodes[other].children < 0)
            {
                // Equal neighbors share the younger edge. Against finer
                // neighbors the coarse edge must already be at full detail.
                unsigned int weight = std::max(node.morph, nodes[other].morph);
                morph |= weight << (3 * (edge + 1));
            }
        }
        patches.push_back({node.x, node.y, node.level, stitch, morph, node.casts, node.nearCaster});
    }
}
}
