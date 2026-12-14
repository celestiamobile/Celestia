// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terraintiles.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numbers>
#include <utility>

#include <celutil/logger.h>
#include "glsupport.h"
#include "shadermanager.h"

namespace celestia::engine
{
TerrainTiles::TerrainTiles(std::unique_ptr<VirtualTexture> vt) :
    texture(std::move(vt)),
    size(texture->getWidth() / texture->getUTileCount(0))
{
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

TerrainWindow
TerrainTiles::window(float pixWidth, const Eigen::Vector3f& eye, int viewportSpan) const
{
    constexpr float pi = std::numbers::pi_v<float>;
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
    int previous = displayed.level - static_cast<int>(texture->baseSplit);
    if (previous > 0 && lod > previous - 0.05f && lod < previous + 1.05f)
        preferred = previous;
    int level = std::min(texture->getLODCount() - 1, std::max(preferred, static_cast<int>(std::log2(samples))));
    TerrainWindow fallback;
    // Sparse pyramids may skip whole levels or only cover selected areas.
    // Keep a common sampling scale across the window, including at the seam.
    for (; level > 0; --level)
    {
        int depth = level + static_cast<int>(texture->baseSplit);
        int rows = 1 << depth;
        float u = lon * rows / pi + 2 * rows - 1.5f;
        float v = (pi * 0.5f - lat) * rows / pi - 1.5f;
        int x = static_cast<int>(std::floor(u)) % (2 * rows);
        int y = static_cast<int>(std::floor(v));
        for (int j = std::max(0, y + 1); j <= std::min(rows - 1, y + 2); ++j)
            for (int i = x + 1; i <= x + 2; ++i)
                if (texture->findTile(depth, i % (2 * rows), j))
                {
                    fallback = {depth, x, y, std::min(depth + steps, TerrainLOD::MaxLevel), u - std::floor(u), v - y};
                    if (level <= preferred)
                        return fallback;
                }
    }
    return fallback;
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
    // A full atlas can exceed one frame's upload budget. Load the four
    // tiles around the eye first, even across the wrap.
    constexpr std::array order{5, 6, 9, 10, 1, 2, 4, 7, 8, 11, 13, 14, 0, 3, 12, 15};
    // Other views advance the resource frame without binding this atlas.
    // Only a new selected window can supersede its pending requests.
    wanted.fill(false);
    for (std::size_t k = 0; k < order.size(); ++k)
    {
        int i = order[k] % 4;
        int j = order[k] / 4;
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
