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

TEST_CASE("Small camera movements retain competing terrain splits at the patch limit")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.01f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 4.0f;
    frustum.transform(transform);
    TerrainView view{bounds, frustum, {0.989f, 0, -0.0001f}, 1.0e-7f, 0, 0.001f, 0};
    view.detail = {1, 0, 0, 7};
    view.detail.total = {0, 255};
    view.detail.pages.fill(view.detail.total);
    TerrainLOD lod;
    auto before = lod.select(view);
    // The last split and its balancing neighbors may not fit together.
    REQUIRE(before.size() > TerrainLOD::MaxLeaves - 3 * TerrainLOD::MaxLevel);
    view.eye.z() = 0.0001f;
    auto retained = [&](const std::vector<TerrainPatch>& after)
    {
        return std::count_if(before.begin(), before.end(), [&](const TerrainPatch& p)
        {
            return std::any_of(after.begin(), after.end(), [&](const TerrainPatch& q)
            {
                return p.x == q.x && p.y == q.y && p.level == q.level && p.stitch == q.stitch;
            });
        });
    };
    auto warm = retained(lod.select(view));
    lod.clearHistory();
    CHECK(warm > retained(lod.select(view)));
}

TEST_CASE("A rejected terrain split does not leave a partial chain of finer neighbors")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.0001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 1.01f;
    frustum.transform(transform);
    TerrainView view{bounds, frustum, {0.0008f, 0.00031f, 1.01f}, 0.00078f, -0.0024f, 0.0003f, 0};
    view.detail = {7, 190, 62, 13};
    view.detail.total = {0, 255};
    view.detail.pages.fill(view.detail.total);

    // This view leaves room for three balancing splits but not the
    // level-12 split that needs them. Check both ends of the chain.
    TerrainLOD lod;
    const auto& patches = lod.select(view);
    auto isLeaf = [&](int x, int y, int level)
    {
        return std::any_of(patches.begin(), patches.end(), [&](const TerrainPatch& patch)
        {
            return patch.x == x && patch.y == y && patch.level == level;
        });
    };
    CHECK(isLeaf(6143, 2038, 12));
    CHECK(isLeaf(767, 253, 9));
    CHECK(isLeaf(1535, 508, 10));
    CHECK(isLeaf(3071, 1018, 11));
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

TEST_CASE("Flat terrain resolves nearby material tiles and coarsens with distance")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.00001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 1.003f;
    frustum.transform(transform);
    TerrainLOD lod;
    TerrainView view{bounds, frustum, {0, 0, 1.003f}, 0.001f, 0, 0, 0};
    auto depth = [&]
    {
        const auto& patches = lod.select(view);
        REQUIRE_FALSE(patches.empty());
        CHECK(patches.size() < TerrainLOD::MaxLeaves);
        return std::max_element(patches.begin(), patches.end(), [](const auto& a, const auto& b)
        {
            return a.level < b.level;
        })->level;
    };
    CHECK(depth() < 10);
    view.materialLevel = 10;
    CHECK(depth() == 10);
    view.detail = {2, 4, 0, 8};
    view.detail.pending = true;
    CHECK(depth() < 10);
    view.detail.pending = false;
    CHECK(depth() == 10);
    view.eye.z() = 2.0f;
    transform(2, 3) = view.eye.z();
    frustum = celestia::math::Frustum(1.5f, 1.0f, 0.00001f, 10.0f);
    frustum.transform(transform);
    CHECK(depth() < 10);
}

TEST_CASE("Virtual height detail crosses longitude zero but not a pole")
{
    TerrainWindow window{4, 30, -2, 8};
    window.total = {10, 220};
    CHECK(window.range(4, 31, 0).valid());
    CHECK(window.range(6, 127, 7).valid());
    CHECK_FALSE(window.range(4, 0, 15).valid());
    CHECK_FALSE(window.range(6, 127, 8).valid());
    CHECK(window.range(3, 0, 0).valid());
    CHECK(window.range(3, 15, 0).valid());
    CHECK_FALSE(window.range(3, 1, 0).valid());
    CHECK_FALSE(window.range(3, 14, 0).valid());
    CHECK_FALSE(window.range(3, 0, 1).valid());
    CHECK_FALSE(TerrainWindow{}.range(0, 0, 0).valid());

    window.pages[10] = {50, 80};
    CHECK(window.range(6, 1, 1).high == 80);
    CHECK(window.range(6, 0, 1).high == 220);
    CHECK_FALSE(window.range(6, 125, 1).valid());
    CHECK(window.range(9, 1, 1).high == 220);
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
    view.detail.total = {128, 128};
    CHECK(lod.select(view).size() == base);
    view.detail.total.high = 255;
    CHECK(lod.select(view).size() > base);
}
