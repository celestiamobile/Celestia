// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terraintiles.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numbers>
#include <utility>

#include <celmath/frustum.h>
#include <celutil/logger.h>
#include "glsupport.h"
#include "shadermanager.h"
#include "surfaceregions.h"
#include "terrain.h"

namespace celestia::engine
{
namespace
{
// The four tiles around the eye come first, even across the wrap.
constexpr std::array TileOrder{5, 6, 9, 10, 1, 2, 4, 7, 8, 11, 13, 14, 0, 3, 12, 15};
constexpr int BlendFrames = 8;

auto pageOrder(const TerrainWindow& view)
{
    auto order = TileOrder;
    if (view.cameraPages != 0)
    {
        // Coverage uses physical atlas slots, not window-relative indices.
        std::stable_partition(order.begin(), order.end(), [&](int i)
        {
            int slot = 4 * ((view.y + i / 4) & 3) + ((view.x + i % 4) & 3);
            return (view.cameraPages & (1u << slot)) != 0;
        });
    }
    return order;
}

bool canBlend(const TerrainWindow& a, const TerrainWindow& b)
{
    return a.anchored && b.anchored && std::abs(a.level - b.level) == 1 &&
           a.handoffLevel() == b.handoffLevel();
}
}

TerrainTiles::TerrainTiles(std::unique_ptr<VirtualTexture> vt, std::shared_ptr<const SurfaceRegions> sources) :
    texture(std::move(vt)),
    regions(std::move(sources)),
    separate(regions ? regions->separatePages() : std::nullopt),
    wide(regions && regions->wide() && !separate),
    coverage(texture->nResolutionLevels),
    size(texture->getWidth() / texture->getUTileCount(0))
{
    if (regions)
    {
        coverage = regions->coverage;
        coverage.resize(texture->nResolutionLevels);
        return;
    }
    // A whole survey that fits the atlas needs no moving boundary. Unwrap
    // longitude around the occupied interval so a survey can cross the seam.
    auto visit = [&](auto& self, const VirtualTexture::TileQuadtreeNode& node, int depth, int x, int y, bool parent) -> void
    {
        if (node.tile && depth > static_cast<int>(texture->baseSplit))
            coverage[depth].add(x, y, 2 << depth, parent);
        for (int i = 0; i < 4; ++i)
            if (node.children[i])
                self(self, *node.children[i], depth + 1, x * 2 + i % 2, y * 2 + i / 2, node.tile != nullptr);
    };
    for (int i = 0; i < 2; ++i)
        visit(visit, texture->tileTree[i], 0, i, 0, false);

    // Keep the last complete survey below the first rolling level. Its
    // address never moves, so only allocate the occupied power-of-two span.
    for (int depth = texture->baseSplit + 1; depth < static_cast<int>(coverage.size()); ++depth)
    {
        const auto& bounds = coverage[depth];
        if (bounds.bottom < 0 || bounds.fits())
            continue;
        const auto& parent = coverage[depth - 1];
        if (parent.fits() && !bounds.missingParent)
        {
            int steps = std::countr_zero(static_cast<unsigned>(size / TerrainLOD::Grid));
            fallback.window = TileCoverage::window(coverage, depth - 1, depth - 1 + steps);
            fallbackColumns = std::bit_ceil(static_cast<unsigned>(parent.right - parent.left + 1));
            fallbackRows = std::bit_ceil(static_cast<unsigned>(parent.bottom - parent.top + 1));
        }
        break;
    }
}

bool
TerrainTiles::hasPage(int depth, int x, int y, bool inherit) const
{
    return regions ? regions->hasPage(depth, x, y, inherit) : texture->findTile(depth, x, y) != nullptr;
}

const TerrainWindow&
TerrainTiles::parentFor(const TerrainWindow& view)
{
    // The catalog is immutable. Sub-tile movement and uploads do not change the parent.
    auto camera = view;
    camera.useCameraOrigin();
    const std::array key{camera.level, camera.x, camera.y, int(camera.anchored)};
    if (regions && key != parentKey)
    {
        cachedParent = regions->fixedParent(camera);
        parentKey = key;
    }
    return cachedParent;
}

TerrainTiles::~TerrainTiles()
{
    if (system)
        system->unregisterCache(this);
    discardAtlas(active);
    discardAtlas(replacement);
    discardAtlas(fallback);
}

void
TerrainTiles::discardAtlas(Atlas& atlas)
{
    if (atlas.id)
        glDeleteTextures(1, &atlas.id);
    atlas = {};
    if (outgoing == &atlas)
        outgoing = nullptr;
    if (&atlas == &fallback)
        showingParent = false;
}

std::unique_ptr<Image>
TerrainTiles::loadBase()
{
    const int width = texture->getWidth();
    if (width > 4096 || size > 1024)
    {
        util::GetLogger()->error("Virtual HeightMap requires level0 width <= 4096 and tiles <= 1024.\n");
        return nullptr;
    }
    const bool wideBase = regions && regions->wide();
    auto image = std::make_unique<Image>(wideBase ? PixelFormat::LumAlpha : PixelFormat::Luminance, width, width / 2);
    const int bytes = size * image->getComponents();
    SurfaceRegions::DecodeCache cache;
    const int columns = texture->getUTileCount(0);
    if (regionalHeights())
        baseCoverage.assign((columns * columns / 2 + 31) / 32, 0);
    for (int v = 0; v < texture->getVTileCount(0); ++v)
    {
        for (int u = 0; u < texture->getUTileCount(0); ++u)
        {
            bool regional = false;
            auto tile = regions ? regions->composePage(texture->baseSplit, u, v, false, &cache, &regional)
                                : loadHeightImage(texture->tileFile(0, u, v));
            const int cell = v * columns + u;
            if (regional)
                baseCoverage[cell / 32] |= 1u << (cell % 32);
            if (!tile || tile->getWidth() != size || tile->getHeight() != size)
            {
                util::GetLogger()->error("Missing or invalid virtual HeightMap base tile {}\n", texture->tileFile(0, u, v));
                return nullptr;
            }
            for (int y = 0; y < size; ++y)
                std::copy_n(tile->getPixelRow(y), bytes, image->getPixelRow(v * size + y) + u * bytes);
        }
    }
    if (!wideBase)
        return image;
    // A base without its own relief usually holds a single value that fits in one byte.
    auto narrow = std::make_unique<Image>(PixelFormat::Luminance, width, width / 2);
    for (int y = 0; y < width / 2; ++y)
    {
        const auto* src = image->getPixelRow(y);
        auto* dst = narrow->getPixelRow(y);
        for (int x = 0; x < width; ++x)
        {
            if (src[2 * x] != src[2 * x + 1])
                return image;
            dst[x] = src[2 * x];
        }
    }
    return narrow;
}

bool
TerrainTiles::attach(ResourceSystem& resources)
{
    if (4 * size > gl::maxTextureSize)
    {
        util::GetLogger()->warn("Height tile atlas exceeds GL texture limit; using base elevations only.\n");
        allocationFailed = true;
        return regionalHeights();
    }
    system = &resources;
    system->registerCache(this);
    return true;
}

void
TileCoverage::add(int x, int y, int columns, bool parent)
{
    if (bottom < 0)
        *this = {x, x, y, y, 1};
    else if (fits())
    {
        int dx = (x - left + columns) % columns;
        if (columns > 4 && dx > columns / 2)
            left -= columns - dx;
        else
            right = std::max(right, left + dx);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
    }
    // A compact rectangle covers at most one cell per modulo-4 pair.
    occupied |= 1u << (4 * (y & 3) + (x & 3));
    count = std::popcount(occupied);
    missingParent |= !parent;
}

bool
TileCoverage::covers(const TileCoverage& coarse, int scale, int columns) const
{
    // A complete finer rectangle already supplies all of these parent tiles.
    int offset = (coarse.left * scale - left + columns) % columns;
    return count == (right - left + 1) * (bottom - top + 1) &&
           offset + (coarse.right - coarse.left + 1) * scale <= right - left + 1 &&
           top <= coarse.top * scale && bottom + 1 >= (coarse.bottom + 1) * scale;
}

static bool
visibleRegion(const TerrainView& view, int rows, float left, float top, float right, float bottom)
{
    constexpr float pi = std::numbers::pi_v<float>;
    float halfTile = pi / (2 * rows);
    float lon = (left + right) * halfTile;
    float lat = pi * 0.5f - (top + bottom) * halfTile;
    float c = std::cos(lat);
    Eigen::Vector3f axis(c * std::cos(lon), std::sin(lat), -c * std::sin(lon));
    // The half-diagonal in lat/lon bounds the angular distance to every
    // point in the survey, including a rectangle crossing longitude zero.
    float angle = halfTile * std::hypot(right - left, bottom - top);
    float height = std::max(std::abs(view.low), std::abs(view.high)) / view.minAxis;
    float radius = angle + height + 2.0e-6f;
    float distance = view.eye.norm();
    float limit = view.horizonAngle(distance) + angle;
    if ((limit >= pi || axis.dot(view.eye) >= distance * std::cos(limit)) &&
        view.frustum.testSphere(axis, radius) != math::FrustumAspect::Outside)
        return true;
    if (view.shadowClip)
    {
        // An off-camera survey can still supply a ridge in the light volume.
        const auto& clip = *view.shadowClip;
        const Eigen::Vector3f center = clip.topRows<3>() * (axis - view.eye).homogeneous();
        return (center.cwiseAbs().array() <= 1.0f + radius * clip.topLeftCorner<3, 3>().rowwise().norm().array()).all();
    }
    return false;
}

TerrainWindow
TileCoverage::window(const std::vector<TileCoverage>& coverage, int depth, int maxLevel)
{
    const auto& bounds = coverage[depth];
    int columns = 2 << depth;
    TerrainWindow survey{depth, (bounds.left + columns) % columns, bounds.top, maxLevel};
    survey.anchored = true;
    // Zooming into a finer copy of the same survey must not restart
    // layer-first refinement and shift the mesh back to the horizon.
    for (int i = depth; i > 0 && !coverage[i].missingParent && coverage[i - 1].fits(); --i)
        ++survey.parentLevels;
    return survey;
}

TerrainWindow
TerrainTiles::window(float pixWidth, TerrainView& view, int viewportSpan)
{
    if (allocationFailed)
        return {};

    // The atlas can hold only one window. Don't let an off-camera survey
    // replace a visible one, even when they use different pyramid levels.
    if (!view.shadowClip)
        return selectWindow(pixWidth, view, viewportSpan);
    auto camera = view;
    camera.shadowClip = nullptr;
    auto visible = selectWindow(pixWidth, camera, viewportSpan, &view);
    view.preferredDepth = camera.preferredDepth;
    if (visible.level > 0)
        return visible;
    auto shadow = selectWindow(pixWidth, view, viewportSpan);
    shadow.casterOnly = shadow.level > 0;
    return shadow;
}

TerrainWindow
TerrainTiles::selectWindow(float pixWidth, TerrainView& view, int viewportSpan, const TerrainView* casters)
{
    constexpr float pi = std::numbers::pi_v<float>;
    const auto& eye = view.eye;
    int steps = std::countr_zero(static_cast<unsigned>(size / TerrainLOD::Grid));
    float lon = std::atan2(-eye.z(), eye.x());
    float lat = std::atan2(eye.y(), std::hypot(eye.x(), eye.z()));
    // Prefer a window whose unfaded diameter (1.3 tiles) spans the view.
    // Longitude tiles narrow toward the poles.
    float samples = 4 * pixWidth / texture->getWidth();
    float fit = 1.3f * pi * pixWidth * std::cos(lat) / (std::max(1, viewportSpan) * (1 << texture->baseSplit));
    float lod = std::log2(std::max(1.0f, std::min(samples, fit)));
    view.preferredDepth = lod + texture->baseSplit;
    int preferred = static_cast<int>(lod);
    // A small hysteresis band avoids reloading the entire atlas when
    // the camera oscillates around a resolution threshold.
    int previous = selectedLevel - static_cast<int>(texture->baseSplit);
    if (previous > 0 && lod > previous - TerrainWindow::LevelHysteresis &&
        lod < previous + (1.0f + TerrainWindow::LevelHysteresis))
        preferred = previous;
    int level = std::min(texture->getLODCount() - 1, std::max(preferred, static_cast<int>(std::log2(samples))));
    int preferredDepth = preferred + static_cast<int>(texture->baseSplit);
    TerrainWindow nearby;
    TerrainWindow distant;
    TileCoverage distantCoverage;
    // Sparse pyramids may skip whole levels or only cover selected areas.
    // Keep a common sampling scale across the window, including at the seam.
    for (; level > 0; --level)
    {
        int depth = level + static_cast<int>(texture->baseSplit);
        int rows = 1 << depth;
        // Preserve the source density: two adjacent atlases can both
        // saturate the mesh limit and therefore need no grid retirement.
        int maxLevel = depth + steps;
        const auto& bounds = coverage[depth];
        if (bounds.bottom < 0)
            continue;
        float u = lon * rows / pi + 2 * rows - 1.5f;
        float v = (pi * 0.5f - lat) * rows / pi - 1.5f;
        int x = static_cast<int>(std::floor(u)) % (2 * rows);
        int y = static_cast<int>(std::floor(v));
        float offsetX = u - std::floor(u);
        float offsetY = v - y;
        bool local = false;
        bool visible = false;
        bool rolling = false;
        const bool preferDetail = distant.level && distant.level <= preferredDepth;
        const auto* parent = regions && preferDetail ? &parentFor(distant) : nullptr;
        // The fallback can inherit a coarser tile if all its children fit.
        bool parentFits = parent && parent->level >= depth && parent->level <= depth + 2;
        auto fitsParent = [&](int col, int row)
        {
            int scale = 1 << (parent->level - depth);
            int first = parent->pageIndex(parent->level, col * scale, row * scale);
            return first >= 0 && first % 4 + scale <= 4 && first / 4 + scale <= 4;
        };
        for (std::size_t k = 0; k < TileOrder.size(); ++k)
        {
            // Sparse regional windows can have only an outer page inside the fade.
            if (k == 4 && !local && (!regions || bounds.fits()))
                break;
            int dx = TileOrder[k] % 4;
            int dy = TileOrder[k] / 4;
            int i = (x + dx) % (2 * rows);
            int j = y + dy;
            if (j < 0 || j >= rows || !hasPage(depth, i, j))
                continue;
            local = true;
            if (bounds.fits())
                break;
            // Clip to the one-tile fade radius before testing visibility.
            // Keep longitude unwrapped within the window across the seam.
            float left = std::max<float>(dx, offsetX + 0.5f);
            float top = std::max<float>(dy, offsetY + 0.5f);
            float right = std::min(dx + 1.0f, offsetX + 2.5f);
            float bottom = std::min(dy + 1.0f, offsetY + 2.5f);
            if (left < right && top < bottom &&
                visibleRegion(view, rows, x + left, y + top, x + right, y + bottom))
            {
                visible = true;
                if (parentFits && !fitsParent(i, j))
                    parentFits = false;
                // Only a contributing page from a larger map requires a rolling fade.
                rolling = rolling || !regions || regions->sources.size() == 1 ||
                    std::any_of(regions->sources.begin(), regions->sources.end(), [&](const auto& source)
                    {
                        return depth < static_cast<int>(source.footprint.size()) && !source.footprint[depth].fits() &&
                               source.texture->findTile(depth, i, j);
                    });
                if (rolling && !parentFits)
                    break;
            }
        }
        TileCoverage selected = bounds;
        TileCoverage atlas = bounds;
        if (regions && !bounds.fits() && !rolling)
        {
            // Fit nearby surveys first so a distant one cannot evict a neighbor.
            surveys.clear();
            for (const auto& source : regions->sources)
            {
                if (depth >= static_cast<int>(source.footprint.size()))
                    continue;
                const auto& area = source.footprint[depth];
                if (!area.fits() || !visibleRegion(view, rows, area.left, area.top, area.right + 1, area.bottom + 1))
                    continue;
                float dx = std::abs(std::remainder(u + 1.5f - (area.left + area.right + 1) * 0.5f, 2.0f * rows));
                dx = std::max(0.0f, dx - (area.right - area.left + 1) * 0.5f);
                float dy = std::max({0.0f, area.top - v - 1.5f, v + 0.5f - area.bottom});
                surveys.emplace_back(dx * dx + dy * dy, &area);
            }
            std::sort(surveys.begin(), surveys.end(), [](auto a, auto b) { return a.first < b.first; });
            TileCoverage combined;
            auto include = [&](const TileCoverage& area)
            {
                auto next = combined;
                for (int j = area.top; j <= area.bottom; ++j)
                    for (int i = area.left; i <= area.right; ++i)
                        if (area.occupied & (1u << (4 * (j & 3) + (i & 3))))
                            next.add((i + 2 * rows) % (2 * rows), j, 2 * rows, !area.missingParent);
                if (next.fits())
                    combined = next;
            };
            for (const auto& survey : surveys)
                include(*survey.second);
            if (combined.fits())
            {
                // Only camera coverage participates in parent/level selection.
                selected = combined;
                if (casters)
                    for (const auto& source : regions->sources)
                    {
                        if (depth >= static_cast<int>(source.footprint.size()))
                            continue;
                        const auto& area = source.footprint[depth];
                        if (area.fits() && visibleRegion(*casters, rows, area.left, area.top, area.right + 1, area.bottom + 1))
                            include(area);
                    }
                atlas = combined;
                local = visible;
                visible = true;
            }
        }
        if (!local && (nearby.level || !selected.fits() || preferDetail))
            continue;
        // Even a neighboring survey can be entirely behind the camera.
        if (bounds.fits())
            visible = visibleRegion(view, rows, bounds.left, bounds.top, bounds.right + 1, bounds.bottom + 1);
        if (!visible)
            continue;
        TerrainWindow window{depth, x, y, maxLevel, offsetX, offsetY};
        if (bounds.fits())
            window = TileCoverage::window(coverage, depth, maxLevel);
        else if (selected.fits())
        {
            window = {depth, (atlas.left + 2 * rows) % (2 * rows), atlas.top, maxLevel};
            window.cameraX = (selected.left + 2 * rows) % (2 * rows);
            window.cameraY = selected.top;
            window.cameraPages = selected.occupied;
            window.anchored = true;
            // Even offscreen pages contribute to the camera's relief bounds.
            // Expand only into empty slots, never evict a camera atlas page.
            if (window.address() != window.cameraAddress())
            {
                for (int i = 0; i < 16; ++i)
                {
                    int col = (window.cameraX + i % 4) % (2 * rows);
                    int row = window.cameraY + i / 4;
                    if (row < rows && window.pageIndex(depth, col, row) < 0 && hasPage(depth, col, row))
                    {
                        window.useCameraOrigin();
                        break;
                    }
                }
            }
        }
        if (!local)
        {
            distant = window;
            distantCoverage = selected;
            continue;
        }
        // Flying beyond a survey can leave only its parents in the local
        // search. Don't drop detail if they add no geographic coverage.
        if (preferDetail)
        {
            if (parentFits && selected.fits())
                parentFits = fitsParent(selected.left, selected.top) && fitsParent(selected.right, selected.bottom);
            if (parentFits || distantCoverage.covers(selected, 1 << (distant.level - depth), 2 << distant.level))
                return distant;
        }
        nearby = window;
        if (level <= preferred)
            return nearby;
    }
    return nearby.level ? nearby : distant;
}

float
TerrainTiles::clearance(const TerrainBounds& base, const Eigen::Vector3f& direction, float distance,
                        const Eigen::Vector3f& axes, float low, float high, float target) const
{
    // Bound projection onto the eye direction in unit ellipsoid space. A
    // triangle (including a morph) cannot project beyond its highest vertex.
    const float minAxis = axes.minCoeff();
    float gap = target;
    auto bound = [&](int x, int y, int rows, float peak, float padding)
    {
        float height = low + (high - low) * (peak / 255.0f);
        float radius = 1.0f + height / (height < 0.0f ? axes.maxCoeff() : minAxis);
        if ((distance - radius) * minAxis >= gap)
            return gap;
        constexpr float pi = std::numbers::pi_v<float>;
        float span = pi / rows;
        float lat = pi * 0.5f - (y + 0.5f) * span;
        float lon = (x + 0.5f) * span;
        float c = std::cos(lat);
        Eigen::Vector3f axis(c * std::cos(lon), std::sin(lat), -c * std::sin(lon));
        float chord = std::max(0.0f, (direction - axis).norm() - span * (0.5f + padding) * std::numbers::sqrt2_v<float>);
        return (distance - radius * std::max(0.0f, 1.0f - 0.5f * chord * chord)) * minAxis;
    };

    // The base may be drawn alone or blended with any resident page.
    auto visit = [&](auto&& self, int level, int x, int y) -> void
    {
        float limit = bound(x, y, 1 << level, base.at(level, x, y).high, 0.0f);
        if (limit >= gap || gap <= 0.0f)
            return;
        if (level + 1 == base.levelCount())
        {
            gap = limit;
            return;
        }
        for (int i = 0; i < 4; ++i)
            self(self, level + 1, 2 * x + i % 2, 2 * y + i / 2);
    };
    visit(visit, 0, 0, 0);
    visit(visit, 0, 1, 0);

    // A zoom reversal can restore the outgoing survey after depth
    // partitioning. Include its peaks, but not an unfinished upload.
    for (const auto* atlas : {&active, &fallback, &replacement})
    {
        if (atlas == &replacement && outgoing != atlas)
            continue;
        const auto& view = atlas->window;
        if (!view.total.valid())
            continue;
        int rows = 1 << view.level;
        for (int i = 0; i < 16 && gap > 0.0f; ++i)
        {
            if (!view.pages[i].valid())
                continue;
            int x = (view.x + i % 4) % (2 * rows);
            int y = view.y + i / 4;
            if (bound(x, y, rows, view.pages[i].high, 0.5f / size) >= gap)
                continue;
            const auto& peaks = atlas->peaks[(y % 4) * 4 + x % 4];
            for (int j = 0; j < Blocks * Blocks; ++j)
                gap = std::min(gap, bound(x * Blocks + j % Blocks, y * Blocks + j / Blocks,
                                          rows * Blocks, peaks[j], 0.5f * Blocks / size));
        }
    }
    return std::max(0.0f, gap);
}

void
TerrainTiles::request(int index, int level, int x, int y, const std::shared_ptr<SurfaceRegions::DecodeCache>& cache)
{
    auto path = regions ? std::filesystem::path{} : texture->tileFile(level - texture->baseSplit, x, y);
    auto result = std::make_shared<std::promise<Page>>();
    pages[index] = result->get_future();
    system->submit([path = std::move(path), result, side = size, sources = regions, separate = separate, level, u = x, v = y, cache]
    {
        Page page;
        auto image = sources ? sources->composePage(level, u, v, separate.has_value(), cache.get(), &page.regional)
                             : loadHeightImage(path);
        if (!image || image->getWidth() != side || image->getHeight() != side)
        {
            util::GetLogger()->error("Expected a {}x{} height tile: {}\n", side, side, path);
            result->set_value({});
            return;
        }
        const int block = side / Blocks;
        for (int y = 0; y < side; ++y)
        {
            const auto* row = image->getPixelRow(y);
            for (int x = 0; x < side; x += block)
            {
                TerrainRange range;
                if (image->getComponents() == 2)
                {
                    for (int i = x; i < x + block; ++i)
                    {
                        float h = packedHeight(row + 2 * i) / 257.0f;
                        range.include({h, h});
                    }
                }
                else
                {
                    auto [lo, hi] = std::minmax_element(row + x, row + x + block);
                    range.low = std::to_integer<unsigned>(*lo);
                    range.high = std::to_integer<unsigned>(*hi);
                }
                if (separate)
                {
                    range.low = 255.0f * separate->offset + separate->scale * range.low;
                    range.high = 255.0f * separate->offset + separate->scale * range.high;
                }
                page.range.include(range);
                auto& peak = page.peaks[(y / block) * Blocks + x / block];
                peak = std::max(peak, range.high);
            }
        }
        page.image = std::move(image);
        result->set_value(std::move(page));
    });
}

void
TerrainTiles::requestPages(TerrainWindow& view, std::bitset<16> overlap)
{
    const bool inherit = regions && &view == &fallback.window;
    auto cache = regions && (inherit || !separate) ? std::make_shared<SurfaceRegions::DecodeCache>() : nullptr;
    int rows = 1 << view.level;
    for (int index : pageOrder(view))
    {
        // The previous batch finished, including any failed reads.
        if (overlap[index] || view.pages[index].valid())
            continue;
        int x = (view.x + index % 4) % (2 * rows);
        int y = view.y + index / 4;
        if (y < 0 || y >= rows || !hasPage(view.level, x, y, inherit))
            continue;
        request(index, view.level, x, y, cache);
        view.pendingPages.set(index);
        view.pending = true;
    }
}

unsigned int
TerrainTiles::createAtlas(int columns, int rows) const
{
    for (int i = 0; i < 8; ++i)
    {
        auto error = glGetError();
        if (error == GL_NO_ERROR)
            break;
        util::GetLogger()->warn("GL error {} before terrain atlas allocation\n", error);
    }
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, wide ? GL_RG8 : GL_R8, columns * size, rows * size, 0,
                 wide ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (auto error = glGetError(); error != GL_NO_ERROR)
    {
        util::GetLogger()->error("Failed to allocate terrain atlas (GL error {})\n", error);
        glDeleteTextures(1, &id);
        return 0;
    }
    return id;
}

static int
pageMask(const TerrainWindow& view, bool castersOnly = false)
{
    // Pad the 4x4 window so one shift exposes a 2x2 neighborhood, including
    // at the borders. Only level 1 wraps across the full longitude range.
    int pages = 0;
    for (int y = 0; y < 4; ++y)
    {
        int row = 0;
        for (int x = 0; x < 4; ++x)
            if (castersOnly ? view.casterPage(y * 4 + x) : view.pages[y * 4 + x].valid())
                row |= 1 << (x + 1);
        if (view.level == 1)
            row |= (row >> 4) | ((row & 2) << 4);
        pages |= row << (6 * (y + 1));
    }
    return pages;
}

bool
TerrainTiles::needsBlend() const
{
    // Uploads run before the first view binds, and shared surfaces may
    // use different normal maps within the same display frame.
    return normalFrame != 0 && normalFrame >= system->previousViewFrame();
}

void
TerrainTiles::advanceBlend()
{
    if (!outgoing || blendFrame == system->firstViewFrame())
        return;
    if (needsBlend() && blendFrame == system->previousViewFrame() && --blendRemaining > 0)
    {
        blendFrame = system->firstViewFrame();
        return;
    }
    endBlend();
}

void
TerrainTiles::endBlend()
{
    if (std::exchange(outgoing, nullptr) == &replacement)
        discardAtlas(replacement);
}

void
TerrainTiles::startBlend(const Atlas& source, bool reverse)
{
    blendFrame = system->firstViewFrame();
    blendRemaining = reverse ? BlendFrames - blendRemaining : BlendFrames;
    outgoing = blendRemaining > 0 ? &source : nullptr;
    if (!outgoing && &source == &replacement)
        discardAtlas(replacement);
}

unsigned int
TerrainTiles::updateWindow(TerrainWindow& view)
{
    // A third level would overwrite one of the two normal sources. Finish
    // this short fade first, but let a reversal reuse the outgoing atlas.
    if (outgoing && view.address() != outgoing->window.address())
    {
        const auto& current = showingParent ? fallback : active;
        if (!view.anchored || canBlend(current.window, view))
            view = current.window;
        else if (view.address() != current.window.address())
            endBlend();
    }
    else if (outgoing == &replacement)
    {
        std::swap(active, replacement);
        startBlend(replacement, true);
    }
    auto& parent = fallback.window;
    auto survey = parentFor(view);
    if (survey.address() == failedSurvey)
        survey = {};
    // Zooming out can promote the resident fallback without another upload.
    if (!survey.level && fallback.id && view.anchored && view.address() == parent.address())
    {
        parent.parentLevels = view.parentLevels;
        survey = parent;
    }
    const bool busy = active.window.pending || replacement.window.pending;
    if (regions && !busy && !parent.pending && !outgoing && survey.address() != parent.address())
    {
        if (!survey.level)
        {
            discardAtlas(fallback);
        }
        else if (active.window.address() == survey.address() && active.window.total.valid())
        {
            discardAtlas(fallback);
            std::swap(active, fallback);
            fallbackColumns = fallbackRows = 4;
            parent.anchored = true;
            parent.offsetX = parent.offsetY = 0;
            requestPages(parent, {});
            showingParent = true;
        }
        else
        {
            unsigned int columns = 1, rows = 1;
            for (unsigned int i = 0; i < 16; ++i)
            {
                const int y = survey.y + i / 4;
                if (y < 1 << survey.level && regions->hasPage(survey.level, (survey.x + i % 4) % (2 << survey.level), y, true))
                {
                    columns = std::max(columns, i % 4 + 1);
                    rows = std::max(rows, i / 4 + 1);
                }
            }
            if (fallback.id && survey.level == parent.level && columns <= fallbackColumns && rows <= fallbackRows)
            {
                auto overlap = survey.reusePages(parent);
                parent = survey;
                requestPages(parent, overlap);
            }
            else
            {
                discardAtlas(fallback);
                parent = survey;
                fallbackColumns = std::bit_ceil(columns);
                fallbackRows = std::bit_ceil(rows);
            }
        }
    }
    // Load the stationary layer first, sharing the decode queue and upload
    // budget with detail. Complete compact surveys need no extra texture.
    if (!busy && parent.level && !fallback.id && (view.level == parent.level || !view.anchored || survey.level))
    {
        fallback.id = createAtlas(fallbackColumns, fallbackRows);
        if (fallback.id)
            requestPages(parent, {});
        else
        {
            failedSurvey = parent.address();
            parent = {};
        }
    }

    // The same texture serves as the primary atlas when zooming out. Keep
    // the fine atlas intact so a reversal can reuse its resident pages.
    if (parent.pending || (fallback.id && view.anchored && view.address() == parent.address()))
    {
        obsolete = replacement.window.pending;
        const auto& atlas = parent.pending && active.window.total.valid() ? active : fallback;
        view = atlas.window;
        return atlas.id;
    }
    if (!active.id)
        active.id = createAtlas();
    if (!active.id && fallback.id)
    {
        // Never sacrifice the primary detail window for optional coverage.
        failedSurvey = parent.address();
        discardAtlas(fallback);
        active.id = createAtlas();
    }
    if (!active.id)
    {
        allocationFailed = true;
        view = {};
        return 0;
    }
    // Finish one bounded batch before changing its addresses. The fade
    // can still follow the eye within a rolling window.
    if (view.address() == active.window.address())
    {
        active.window.offsetX = view.offsetX;
        active.window.offsetY = view.offsetY;
        active.window.anchored = view.anchored;
        active.window.cameraX = view.cameraX;
        active.window.cameraY = view.cameraY;
        active.window.cameraPages = view.cameraPages;
        active.window.parentLevels = view.parentLevels;
        view = active.window;
    }
    else
    {
        auto overlap = view.reusePages(active.window);
        if (!busy)
        {
            requestPages(view, overlap);
            if (view.pending && !view.total.valid() && active.window.total.valid())
                replacement.window = view;
            else
                active.window = view;
        }
        view.pending = active.window.pending || replacement.window.pending;
    }
    obsolete = replacement.window.pending && !view.needsReplacement(replacement.window);
    // Don't start a crossfade while its destination is still changing.
    if (!view.total.valid() || (showingParent && view.pending && needsBlend() && canBlend(parent, view)))
    {
        // Keep the last displayed layer until the new one has usable pages.
        if (parent.total.valid() && (showingParent || !active.window.total.valid()))
        {
            view = parent;
            return fallback.id;
        }
        if (active.window.total.valid())
            view = active.window;
    }
    return active.id;
}

void
TerrainTiles::bindCoverage(CelestiaGLProgram& program, const TerrainView& view) const
{
    glUniform1iv(program.regionalBaseLocation, static_cast<GLsizei>(baseCoverage.size()), baseCoverage.data());
    program.intParam("baseColumns") = texture->getUTileCount(0);
    program.intParam("regionalPages") = static_cast<int>(view.detail.cameraWindow().regionalPages.to_ulong());
    program.intParam("regionalParent") = view.fallback ? static_cast<int>(view.fallback->regionalPages.to_ulong()) : 0;
}

void
TerrainTiles::bind(TerrainView& terrain, CelestiaGLProgram& program, const Observer* observer, const Surface* surface)
{
    auto& view = terrain.detail;
    const bool casterOnly = view.casterOnly;
    requested.select(view, observer, surface, terrain.displayFrame, terrain.previousFrame);
    if (!view.level)
    {
        program.heightTile = Eigen::Vector4f::Zero();
        return;
    }
    if (!view.casterOnly)
        selectedLevel = view.level;
    // Promote a replacement with just the camera's pages first. A later
    // expansion reuses them and cannot stall promotion on a slow caster.
    view.prioritizeCamera(active.window);
    advanceBlend();
    auto id = updateWindow(view);
    view.casterOnly = casterOnly;
    const bool wasParent = std::exchange(showingParent, id != 0 && id == fallback.id);
    if (wasParent != showingParent)
    {
        const auto& source = wasParent ? fallback : active;
        const auto& destination = showingParent ? fallback : active;
        if (needsBlend() && source.window.total.valid() && view.total.valid() && canBlend(source.window, view) &&
            !parentFor(view).level)
            startBlend(source, outgoing == &destination);
        else
            endBlend();
    }
    glBindTexture(GL_TEXTURE_2D, id);
    if (!view.total.valid())
    {
        program.heightTile = Eigen::Vector4f::Zero();
        return;
    }
    // Don't let the first draw after a gap revive an undisplayed survey.
    const bool deriveNormals = !casterOnly && program.derivesTerrainNormals();
    if (deriveNormals)
        normalFrame = terrain.displayFrame;
    // A stationary survey can reuse the fallback sampler for the outgoing
    // atlas. Only its normals are needed; it must not affect mesh selection.
    const Atlas* secondary = nullptr;
    float weight = 0.0f;
    if (fallback.window.total.valid() && view.level > fallback.window.level &&
        (!view.anchored || parentFor(view).address() == fallback.window.address()))
    {
        secondary = &fallback;
        terrain.fallback = &fallback.window;
    }
    else if (deriveNormals && outgoing && canBlend(outgoing->window, view))
    {
        secondary = outgoing;
        weight = static_cast<float>(blendRemaining) / BlendFrames;
    }
    if (secondary)
    {
        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_2D, secondary->id);
        glActiveTexture(GL_TEXTURE9);
    }
    const auto camera = view.cameraWindow();
    if (!camera.total.valid())
        program.heightTile = Eigen::Vector4f::Zero();
    else
        setHeightParameters(program, camera, secondary ? &secondary->window : nullptr, weight);
}

void
TerrainTiles::setHeightParameters(CelestiaGLProgram& program, const TerrainWindow& view,
                                  const TerrainWindow* parent, float weight) const
{
    program.heightTile = Eigen::Vector4f(view.x + view.offsetX, view.y + view.offsetY, 1 << view.level, size);
    program.heightWindowFade = view.anchored ? 0.0f : 1.0f;
    int casters = view.address() != view.cameraAddress() && !view.casterOnly ? pageMask(view, true) : 0;
    program.heightPages = pageMask(view) & ~casters;
    program.intParam("casterPages") = casters;
    program.intParam("wideDetail") = wide ? 1 : 0;
    const auto survey = separate.value_or(SurveyPages{});
    program.vec2Param("surveyRange") = Eigen::Vector2f(survey.offset, survey.scale);
    if (parent)
    {
        program.vec4Param("heightParent") = Eigen::Vector4f(parent->x, parent->y, 1 << parent->level, weight);
        program.intParam("heightParentPages") = pageMask(*parent);
    }
    else
        program.vec4Param("heightParent") = Eigen::Vector4f::Zero();
}

std::size_t
TerrainTiles::drainReady(std::size_t byteBudget)
{
    advanceBlend();
    bool switching = replacement.window.pending;
    bool loadingParent = fallback.window.pending;
    auto& target = loadingParent ? fallback : switching ? replacement : active;
    auto& view = target.window;
    if (!view.pending || byteBudget == 0)
        return 0;

    std::array<int, 16> ready;
    std::size_t count = 0;
    bool waiting = false;
    for (int i : pageOrder(view))
    {
        if (!pages[i].valid())
            continue;
        if (pages[i].wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            ready[count++] = i;
        else if (switching)
            return 0;
        else
            waiting = true;
    }
    if (switching && obsolete)
    {
        pages = {};
        discardAtlas(replacement);
        return 0;
    }

    // The upload loop allows the last page to cross the byte budget.
    const std::size_t tileBytes = size * size * (wide ? 2 : 1);
    const bool needsStaging = count > 1 + (byteBudget - 1) / tileBytes;
    const bool blend = switching && needsBlend() && !showingParent && canBlend(active.window, view) &&
                       !parentFor(view).level;
    if (switching && !target.id && (needsStaging || blend))
    {
        if (!regions || !fallback.id)
            target.id = createAtlas();
        if (!target.id && needsStaging)
        {
            // With no room for staging, stream into the existing atlas
            // like a cold start. Keep the decoded pages for the next drain.
            active.window = std::exchange(view, TerrainWindow{});
            return 0;
        }
    }

    view.pending = waiting;
    std::size_t bytes = 0;
    for (std::size_t k = 0; k < count; ++k)
    {
        if (bytes >= byteBudget)
        {
            view.pending = true;
            break;
        }
        int i = ready[k];
        view.pendingPages.reset(i);
        if (auto page = pages[i].get(); page.image)
        {
            if (bytes == 0)
                glBindTexture(GL_TEXTURE_2D, target.id ? target.id : active.id);
            int x = (view.x + i % 4) % 4;
            int y = (view.y + i / 4) % 4;
            int column = loadingParent ? x % fallbackColumns : x;
            int row = loadingParent ? y % fallbackRows : y;
            glTexSubImage2D(GL_TEXTURE_2D, 0, column * size, row * size,
                            size, size, wide ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, page.image->getPixels());
            bytes += tileBytes;
            view.pages[i] = page.range;
            view.regionalPages[i] = page.regional;
            (target.id ? target : active).peaks[y * 4 + x] = page.peaks;
            view.total.include(page.range);
        }
    }
    if (loadingParent && !view.pending && !view.total.valid())
    {
        // No parent page decoded. Skip this unusable level on later zooms.
        if (regions)
            failedSurvey = view.address();
        else
            coverage[view.level].bottom = -1;
        discardAtlas(fallback);
    }
    else if (switching && !view.pending)
    {
        if (replacement.id && view.total.valid())
        {
            std::swap(active, replacement);
            if (blend)
            {
                startBlend(replacement, false);
                return bytes;
            }
        }
        else
            active.window = view;
        discardAtlas(replacement);
    }
    return bytes;
}
}
