// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <doctest.h>

#include <celengine/terrain.h>
#include <celengine/terrainlod.h>
#include <celmath/frustum.h>

namespace
{
using namespace celestia::engine;

Image flatMap()
{
    Image image(PixelFormat::Luminance, 256, 128);
    for (int y = 0; y < 128; ++y)
        std::fill_n(image.getPixelRow(y), 256, std::byte{128});
    return image;
}
}

TEST_CASE("Terrain bounds include bilinear neighbors, wrapping only longitude")
{
    auto image = flatMap();
    image.getPixelRow(0)[0] = std::byte{255};
    image.getPixelRow(64)[128] = std::byte{0};
    TerrainBounds bounds(image);
    CHECK(bounds.at(3, 15, 0).high == 255);
    CHECK(bounds.at(3, 0, 7).high == 128);
    CHECK(bounds.at(3, 7, 3).low == 0);
    CHECK(bounds.at(0, 0, 0).low == 0);
    CHECK(bounds.at(0, 1, 0).high == 255);
    CHECK(bounds.at(10, 2047, 0).high == 255);
}

TEST_CASE("Terrain budget leaves a complete, balanced sphere across the antimeridian")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.01f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 4.0f;
    frustum.transform(transform);
    TerrainLOD lod;
    // Disable horizon rejection to inspect the entire tree, with a near
    // surface eye at the longitude wrap and a deliberately tiny error target.
    auto& patches = lod.select({bounds, frustum, {0.989f, 0, 0}, 1.0e-7f, 0, 0.001f, 0});
    REQUIRE(patches.size() <= TerrainLOD::MaxLeaves);
    REQUIRE(patches.size() > TerrainLOD::MaxLeaves - 3);
    double area = 0;
    int stitched = 0;
    for (const auto& patch : patches)
    {
        int rows = 1 << patch.level;
        area += 0.5 / rows / rows;
        for (int edge = 0; edge < 4; ++edge)
        {
            int x = (patch.x + (edge == 1) - (edge == 0) + 2 * rows) % (2 * rows);
            int y = patch.y + (edge == 3) - (edge == 2);
            if (y < 0 || y == rows)
                continue;
            auto neighbor = std::find_if(patches.begin(), patches.end(), [&](const TerrainPatch& other)
            {
                int shift = patch.level - other.level;
                return shift >= 0 && (x >> shift) == other.x && (y >> shift) == other.y;
            });
            bool coarse = neighbor != patches.end() && neighbor->level < patch.level;
            if (coarse)
            {
                CHECK(neighbor->level == patch.level - 1);
                ++stitched;
            }
            CHECK(((patch.stitch >> edge) & 1) == static_cast<int>(coarse));
        }
    }
    CHECK(area == 1.0);
    CHECK(stitched > 0);
}

TEST_CASE("Terrain selection rejects a planet behind the camera")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(0.7f, 1.5f, 0.001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = -4.0f;
    frustum.transform(transform);
    TerrainLOD lod;
    CHECK(lod.select({bounds, frustum, {0, 0, -4}, 0.001f, -0.01f, 0.01f, 0}).empty());
}

TEST_CASE("Virtual height detail crosses longitude zero but not a pole")
{
    TerrainWindow window{4, 30, -2, 8};
    CHECK(window.contains(4, 31, 0));
    CHECK(window.contains(6, 127, 7));
    CHECK_FALSE(window.contains(4, 0, 15));
    CHECK_FALSE(window.contains(6, 127, 8));
    CHECK(window.contains(3, 0, 0));
    CHECK(window.contains(3, 15, 0));
    CHECK_FALSE(window.contains(3, 1, 0));
    CHECK_FALSE(window.contains(3, 14, 0));
    CHECK_FALSE(window.contains(3, 0, 1));
    CHECK_FALSE(TerrainWindow{}.contains(0, 0, 0));
}

TEST_CASE("Virtual terrain refines for resident relief, not pending or flat pages")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.01f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 4.0f;
    frustum.transform(transform);
    TerrainLOD lod;
    TerrainView view{bounds, frustum, {1.2f, 0, 0}, 0.001f, 0, 0.01f, 0};
    auto base = lod.select(view).size();
    REQUIRE(base > 0);
    view.detail = {2, 6, 0, 8};
    CHECK(lod.select(view).size() == base);
    view.detail.low = view.detail.high = 128;
    CHECK(lod.select(view).size() == base);
    view.detail.high = 255;
    CHECK(lod.select(view).size() > base);
}
