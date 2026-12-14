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

void
TerrainTiles::attach(ResourceSystem& resources)
{
    if (4 * size > gl::maxTextureSize)
    {
        util::GetLogger()->warn("Height tile atlas exceeds GL texture limit; using base elevations only.\n");
        return;
    }
    system = &resources;
    system->registerCache(this);
}

TerrainWindow
TerrainTiles::window(float pixWidth, const Eigen::Vector3f& eye) const
{
    if (!system)
        return {};
    constexpr float pi = std::numbers::pi_v<float>;
    int steps = std::countr_zero(static_cast<unsigned>(size / TerrainLOD::Grid));
    int level = std::min({texture->getLODCount() - 1,
                          static_cast<int>(std::log2(4 * pixWidth / texture->getWidth())),
                          TerrainLOD::MaxLevel - steps - static_cast<int>(texture->baseSplit)});
    float lon = std::atan2(-eye.z(), eye.x());
    float lat = std::atan2(eye.y(), std::hypot(eye.x(), eye.z()));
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
                    return {depth, x, y, depth + steps, u - std::floor(u), v - y};
    }
    return {};
}

void
TerrainTiles::request(Slot& slot, int level, int x, int y)
{
    // Don't enqueue unbounded work during a fast camera move. Each slot owns
    // at most one decode, even if it is no longer in the current window.
    if (slot.pending.valid())
        return;
    slot = {level, x, y, 255, 0, {}};
    if (!texture->findTile(level, x, y))
        return;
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
        result->set_value({std::move(image), std::to_integer<std::uint8_t>(*lo), std::to_integer<std::uint8_t>(*hi)});
    });
}

void
TerrainTiles::bind(TerrainWindow& view, CelestiaGLProgram& program)
{
    if (!atlas)
    {
        glGenTextures(1, &atlas);
        glBindTexture(GL_TEXTURE_2D, atlas);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 4 * size, 4 * size, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    glBindTexture(GL_TEXTURE_2D, atlas);
    const int rows = 1 << view.level;
    Eigen::Matrix4f weights = Eigen::Matrix4f::Zero();
    for (int j = 0; j < 4; ++j)
    {
        int y = view.y + j;
        if (y < 0 || y >= rows)
            continue;
        for (int i = 0; i < 4; ++i)
        {
            int x = (view.x + i) % (2 * rows);
            auto& slot = slots[(y % 4) * 4 + x % 4];
            if (slot.level != view.level || slot.x != x || slot.y != y)
                request(slot, view.level, x, y);
            else if (slot.low <= slot.high)
            {
                weights(j, i) = 1.0f;
                view.low = std::min(view.low, slot.low);
                view.high = std::max(view.high, slot.high);
            }
        }
    }
    program.heightTile = Eigen::Vector4f(view.x + view.offsetX, view.y + view.offsetY, rows, size);
    program.heightWeights = weights;
}

std::size_t
TerrainTiles::drainReady(std::size_t byteBudget)
{
    std::size_t bytes = 0;
    for (auto& slot : slots)
    {
        if (bytes >= byteBudget)
            break;
        if (!slot.pending.valid() || slot.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            continue;
        if (auto page = slot.pending.get(); page.image)
        {
            glBindTexture(GL_TEXTURE_2D, atlas);
            glTexSubImage2D(GL_TEXTURE_2D, 0, (slot.x % 4) * size, (slot.y % 4) * size,
                            size, size, GL_RED, GL_UNSIGNED_BYTE, page.image->getPixels());
            bytes += page.image->getSize();
            slot.low = page.low;
            slot.high = page.high;
        }
    }
    return bytes;
}
}
