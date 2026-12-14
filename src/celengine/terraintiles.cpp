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

namespace celestia::engine
{
namespace
{
// The four tiles around the eye come first, even across the wrap.
constexpr std::array TileOrder{5, 6, 9, 10, 1, 2, 4, 7, 8, 11, 13, 14, 0, 3, 12, 15};
}

TerrainTiles::TerrainTiles(std::unique_ptr<VirtualTexture> vt) :
    texture(std::move(vt)),
    coverage(texture->nResolutionLevels),
    size(texture->getWidth() / texture->getUTileCount(0))
{
    // A whole survey that fits the atlas needs no moving boundary. Unwrap
    // longitude around the occupied interval so a survey can cross the seam.
    auto visit = [&](auto& self, const VirtualTexture::TileQuadtreeNode& node, int depth, int x, int y) -> void
    {
        if (node.tile && depth > static_cast<int>(texture->baseSplit))
        {
            auto& bounds = coverage[depth];
            if (bounds.bottom < 0)
                bounds = {x, x, y, y, 1};
            else if (bounds.fits())
            {
                ++bounds.count;
                int cols = 2 << depth;
                int dx = (x - bounds.left + cols) % cols;
                if (cols > 4 && dx > cols / 2)
                    bounds.left -= cols - dx;
                else
                    bounds.right = std::max(bounds.right, bounds.left + dx);
                bounds.top = std::min(bounds.top, y);
                bounds.bottom = std::max(bounds.bottom, y);
            }
        }
        for (int i = 0; i < 4; ++i)
            if (node.children[i])
                self(self, *node.children[i], depth + 1, x * 2 + i % 2, y * 2 + i / 2);
    };
    for (int i = 0; i < 2; ++i)
        visit(visit, texture->tileTree[i], 0, i, 0);
}

TerrainTiles::~TerrainTiles()
{
    if (system)
        system->unregisterCache(this);
    if (atlas)
        glDeleteTextures(1, &atlas);
}

std::unique_ptr<Image>
TerrainTiles::loadBase() const
{
    const int width = texture->getWidth();
    if (width > 4096 || size > 1024)
    {
        util::GetLogger()->error("Virtual HeightMap requires level0 width <= 4096 and tiles <= 1024.\n");
        return nullptr;
    }
    auto image = std::make_unique<Image>(PixelFormat::Luminance, width, width / 2);
    for (int v = 0; v < texture->getVTileCount(0); ++v)
    {
        for (int u = 0; u < texture->getUTileCount(0); ++u)
        {
            auto path = texture->tileFile(0, u, v);
            auto tile = loadHeightImage(path);
            if (!tile || tile->getWidth() != size || tile->getHeight() != size)
            {
                util::GetLogger()->error("Missing or invalid virtual HeightMap base tile {}\n", path);
                return nullptr;
            }
            for (int y = 0; y < size; ++y)
                std::copy_n(tile->getPixelRow(y), size, image->getPixelRow(v * size + y) + u * size);
        }
    }
    return image;
}

bool
TerrainTiles::attach(ResourceSystem& resources)
{
    if (4 * size > gl::maxTextureSize)
    {
        util::GetLogger()->warn("Height tile atlas exceeds GL texture limit; using base elevations only.\n");
        return false;
    }
    system = &resources;
    system->registerCache(this);
    return true;
}

bool
TerrainTiles::Coverage::covers(const Coverage& coarse, int scale, int columns) const
{
    // A complete finer rectangle already supplies all of these parent tiles.
    int offset = (coarse.left * scale - left + columns) % columns;
    return count == (right - left + 1) * (bottom - top + 1) &&
           offset + (coarse.right - coarse.left + 1) * scale <= right - left + 1 &&
           top <= coarse.top * scale && bottom + 1 >= (coarse.bottom + 1) * scale;
}

static bool
visibleRegion(const TerrainView& view, int rows, int tileSize, float left, float top, float right, float bottom)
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
    if (view.shadows)
    {
        // terrainLight's 24 steps plus refinement reach < 250 texels,
        // capped at 0.04 radians. Bound the path along parallel + meridian.
        float spacing = pi / (static_cast<float>(rows) * tileSize);
        angle += std::numbers::sqrt2_v<float> * std::min(0.04f, 250.0f * spacing);
    }
    float height = std::max(std::abs(view.low), std::abs(view.high)) / view.minAxis;
    if (view.frustum.testSphere(axis, angle + height + 2.0e-6f) == math::FrustumAspect::Outside)
        return false;
    float distance = view.eye.norm();
    float limit = view.horizonAngle(distance) + angle;
    return limit >= pi || axis.dot(view.eye) >= distance * std::cos(limit);
}

TerrainWindow
TerrainTiles::window(float pixWidth, const TerrainView& view, int viewportSpan) const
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
    int preferred = static_cast<int>(lod);
    // A small hysteresis band avoids reloading the entire atlas when
    // the camera oscillates around a resolution threshold.
    int previous = selectedLevel - static_cast<int>(texture->baseSplit);
    if (previous > 0 && lod > previous - 0.05f && lod < previous + 1.05f)
        preferred = previous;
    int level = std::min(texture->getLODCount() - 1, std::max(preferred, static_cast<int>(std::log2(samples))));
    int preferredDepth = preferred + static_cast<int>(texture->baseSplit);
    TerrainWindow nearby;
    TerrainWindow distant;
    // Sparse pyramids may skip whole levels or only cover selected areas.
    // Keep a common sampling scale across the window, including at the seam.
    for (; level > 0; --level)
    {
        int depth = level + static_cast<int>(texture->baseSplit);
        int rows = 1 << depth;
        int maxLevel = std::min(depth + steps, TerrainLOD::MaxLevel);
        const auto& bounds = coverage[depth];
        if (bounds.bottom < 0)
            continue;
        TerrainWindow anchored{depth, (bounds.left + 2 * rows) % (2 * rows), bounds.top, maxLevel};
        float u = lon * rows / pi + 2 * rows - 1.5f;
        float v = (pi * 0.5f - lat) * rows / pi - 1.5f;
        int x = static_cast<int>(std::floor(u)) % (2 * rows);
        int y = static_cast<int>(std::floor(v));
        float offsetX = u - std::floor(u);
        float offsetY = v - y;
        bool local = false;
        bool visible = false;
        for (std::size_t k = 0; k < TileOrder.size(); ++k)
        {
            // Only search the outer ring if a local rolling tile exists
            // but is offscreen. Empty slots cannot contribute to the view.
            if (k == 4 && !local)
                break;
            int dx = TileOrder[k] % 4;
            int dy = TileOrder[k] / 4;
            int i = (x + dx) % (2 * rows);
            int j = y + dy;
            if (j < 0 || j >= rows || !texture->findTile(depth, i, j))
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
                visibleRegion(view, rows, size, x + left, y + top, x + right, y + bottom))
            {
                visible = true;
                break;
            }
        }
        // A distant survey is only a fallback for missing local relief.
        if (!local && (nearby.level || !bounds.fits() || (distant.level && distant.level <= preferredDepth)))
            continue;
        // Even a neighboring survey can be entirely behind the camera.
        if (bounds.fits())
            visible = visibleRegion(view, rows, size, bounds.left, bounds.top, bounds.right + 1, bounds.bottom + 1);
        if (!visible)
            continue;
        if (!local)
        {
            distant = anchored;
            continue;
        }
        // Flying beyond a survey can leave only its parents in the local
        // search. Don't drop detail if they add no geographic coverage.
        if (distant.level && distant.level <= preferredDepth &&
            coverage[distant.level].covers(bounds, 1 << (distant.level - depth), 2 << distant.level))
            return distant;
        if (bounds.fits())
            nearby = anchored;
        else
            nearby = {depth, x, y, maxLevel, offsetX, offsetY};
        if (level <= preferred)
            return nearby;
    }
    return nearby.level ? nearby : distant;
}

bool
TerrainTiles::request(Slot& slot, int level, int x, int y)
{
    if (slot.level == level && slot.x == x && slot.y == y)
        return true;
    // Don't enqueue unbounded work during a fast camera move. Each slot owns
    // at most one decode, even if it is no longer in the current window.
    if (slot.pending.valid())
        return false;
    slot = {level, x, y, {}, {}};
    if (!texture->findTile(level, x, y))
        return true;
    auto path = texture->tileFile(level - texture->baseSplit, x, y);
    auto result = std::make_shared<std::promise<Page>>();
    slot.pending = result->get_future();
    system->submit([path = std::move(path), result, side = size]
    {
        auto image = loadHeightImage(path);
        if (!image || image->getWidth() != side || image->getHeight() != side)
        {
            util::GetLogger()->error("Expected a {}x{} height tile: {}\n", side, side, path);
            result->set_value({});
            return;
        }
        auto* begin = image->getPixels();
        auto [lo, hi] = std::minmax_element(begin, begin + side * side);
        result->set_value({std::move(image), {std::to_integer<std::uint8_t>(*lo), std::to_integer<std::uint8_t>(*hi)}});
    });
    return true;
}

void
TerrainTiles::bind(TerrainWindow& view, CelestiaGLProgram& program)
{
    // Two alternating views must not evict each other's tiles every draw.
    // Prefer the wider window, breaking ties by tile address. A single
    // moving view waits at most one draw for a new address.
    auto previous = std::exchange(requested, view);
    auto key = [](const TerrainWindow& w) { return std::array{w.level, w.x, w.y}; };
    if (previous.level > 0 && key(previous) < key(view))
        view = previous;
    // Uploads invalidate the displayed fallback, not the selected level.
    selectedLevel = view.level;

    if (!atlas)
    {
        glGenTextures(1, &atlas);
        glBindTexture(GL_TEXTURE_2D, atlas);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 4 * size, 4 * size, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    else
        glBindTexture(GL_TEXTURE_2D, atlas);

    const int rows = 1 << view.level;
    Eigen::Matrix4f weights = Eigen::Matrix4f::Zero();
    // Other views advance the resource frame without binding this atlas.
    // Only a new selected window can supersede its pending requests.
    wanted.fill(false);
    for (std::size_t k = 0; k < TileOrder.size(); ++k)
    {
        int i = TileOrder[k] % 4;
        int j = TileOrder[k] / 4;
        int x = (view.x + i) % (2 * rows);
        int y = view.y + j;
        uploadOrder[k] = static_cast<std::uint8_t>(((y + 4) % 4) * 4 + x % 4);
        if (y < 0 || y >= rows)
            continue;
        auto index = uploadOrder[k];
        auto& slot = slots[index];
        wanted[index] = request(slot, view.level, x, y);
        if (wanted[index] && slot.range.valid())
        {
            weights(j, i) = 1.0f;
            view.pages[j * 4 + i] = slot.range;
            view.total.include(slot.range);
        }
        view.pending |= slot.pending.valid();
    }
    // Requests replace slot metadata before they overwrite the atlas. Keep
    // drawing the previous level until the first replacement upload.
    if (!view.total.valid() && view.pending && displayed.total.valid())
    {
        view = displayed;
        weights = displayedWeights;
    }
    else
    {
        displayed = view;
        displayedWeights = weights;
    }
    program.heightTile = Eigen::Vector4f(view.x + view.offsetX, view.y + view.offsetY, 1 << view.level, size);
    program.heightWindowFade = coverage[view.level].fits() ? 0.0f : 1.0f;
    program.heightWeights = weights;
}

std::size_t
TerrainTiles::drainReady(std::size_t byteBudget)
{
    // Obsolete decodes must neither delay a level change nor overwrite the atlas.
    std::array<bool, 16> ready{};
    bool waiting = false;
    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        auto& slot = slots[i];
        if (!slot.pending.valid())
            continue;
        bool done = slot.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        if (!wanted[i])
        {
            if (done)
                slot = {};
            continue;
        }
        ready[i] = done;
        waiting |= !done && displayed.total.valid() && slot.level != displayed.level;
    }
    if (waiting)
        return 0;

    std::size_t bytes = 0;
    for (auto index : uploadOrder)
    {
        auto& slot = slots[index];
        if (bytes >= byteBudget)
            break;
        if (!ready[index])
            continue;
        if (auto page = slot.pending.get(); page.image)
        {
            displayed = {};
            glBindTexture(GL_TEXTURE_2D, atlas);
            glTexSubImage2D(GL_TEXTURE_2D, 0, (slot.x % 4) * size, (slot.y % 4) * size,
                            size, size, GL_RED, GL_UNSIGNED_BYTE, page.image->getPixels());
            bytes += page.image->getSize();
            slot.range = page.range;
        }
    }
    return bytes;
}
}
