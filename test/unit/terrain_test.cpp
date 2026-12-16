// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numbers>

#include <doctest.h>

#include <celengine/observer.h>
#include <celengine/surface.h>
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

TEST_CASE("Terrain windows reuse only overlapping pages of the same level")
{
    TerrainWindow old{3, 15, 2, 7};
    old.pages[0] = {0, 255};
    old.pages[5] = {20, 40};
    old.pages[15] = {30, 60};

    TerrainWindow same{3, 15, 2, 7};
    CHECK(same.reusePages(old).all());
    CHECK(same.pages.back().high == 60);

    TerrainWindow moved{3, 0, 3, 7};
    auto overlap = moved.reusePages(old);
    CHECK(overlap.count() == 9);
    CHECK(overlap[1]);
    CHECK_FALSE(moved.pages[1].valid());
    CHECK_FALSE(overlap[3]);
    CHECK(moved.pages[0].low == 20);
    CHECK(moved.pages[10].high == 60);
    CHECK_FALSE(moved.pages[15].valid());
    CHECK(moved.total.low == 20);
    CHECK(moved.total.high == 60);

    TerrainWindow finer{4, 0, 3, 8};
    CHECK_FALSE(finer.needsReplacement(moved));
    finer.reusePages(moved);
    CHECK_FALSE(finer.total.valid());
}

TEST_CASE("Rolling a terrain window preserves each tile's range across the seam and at a pole")
{
    TerrainWindow old{3, 14, 0, 7};
    for (std::uint8_t i = 0; i < 16; ++i)
        old.pages[i] = {i, i};

    for (int dx : {-3, -1, 1, 3})
    {
        for (int dy : {-1, 0, 1})
        {
            TerrainWindow moved{3, (old.x + dx) % 16, dy, 7};
            auto overlap = moved.reusePages(old);
            CHECK(overlap.count() == static_cast<std::size_t>((4 - std::abs(dx)) * (4 - std::abs(dy))));
            for (int i = 0; i < 16; ++i)
            {
                int x = i % 4 + dx;
                int y = i / 4 + dy;
                bool resident = x >= 0 && x < 4 && y >= 0 && y < 4;
                CHECK(overlap[i] == resident);
                CHECK(moved.pages[i].valid() == resident);
                if (resident)
                    CHECK(moved.pages[i].low == 4 * y + x);
            }
        }
    }
}

TEST_CASE("An overlapping empty tile does not cancel a needed terrain replacement")
{
    TerrainWindow active{3, 0, 2, 7};
    active.pages[0] = {10, 30};
    TerrainWindow moved{3, 3, 2, 7};
    auto overlap = moved.reusePages(active);
    CHECK(overlap[0]);
    CHECK_FALSE(moved.total.valid());
    CHECK(moved.needsReplacement({3, 4, 2, 7}));
    CHECK_FALSE(moved.needsReplacement({3, 3, 6, 7}));
}

TEST_CASE("Returning toward resident terrain cancels an overlapping replacement")
{
    for (int x : {0, 4})
    {
        TerrainWindow active{3, x, 2, 7};
        active.pages.fill({20, 40});
        TerrainWindow replacement{3, 4 - x, 2, 7};
        TerrainRequest previous{replacement};
        TerrainWindow returning{3, x == 0 ? 1 : 3, 2, 7};
        previous.select(returning, nullptr, nullptr);
        returning.reusePages(active);
        CHECK(returning.pages[5].valid());
        CHECK_FALSE(returning.needsReplacement(replacement));
    }

    TerrainWindow replacement{3, 4, 2, 7};
    TerrainWindow onward{3, 5, 2, 7};
    CHECK(onward.needsReplacement(replacement));
    CHECK_FALSE((TerrainWindow{3, 8, 2, 7}.needsReplacement(replacement)));
    CHECK((TerrainWindow{3, 15, 2, 7}.needsReplacement({3, 0, 2, 7})));
}

TEST_CASE("Split terrain views still prefer the coarser request in either order")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer first(settings), second(settings);
    Surface surface;
    TerrainRequest previous{{3, 4, 2, 7}, &first, &surface};
    TerrainWindow finer{4, 8, 4, 8};
    previous.select(finer, &second, &surface);
    CHECK(finer.level == 3);
    TerrainWindow coarse{3, 4, 2, 7};
    previous.select(coarse, &first, &surface);
    CHECK(coarse.level == 3);
}

TEST_CASE("Two surfaces sharing a height map settle on one window for the same observer")
{
    Observer observer(std::make_shared<ObserverSettings>());
    Surface first, second;
    TerrainRequest previous;
    for (int x : {1, 8, 1, 8})
    {
        TerrainWindow view{3, x, 2, 7};
        previous.select(view, &observer, x == 1 ? &first : &second);
        CHECK(view.x == 1);
        CHECK(previous.window.x == x);
    }
    TerrainWindow moving{3, 9, 2, 7};
    previous.select(moving, &observer, &second);
    CHECK(moving.x == 9);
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

TEST_CASE("Terrain clearance excludes distant peaks but respects nearby relief")
{
    auto image = flatMap();
    image.getPixelRow(64)[0] = std::byte{255};
    TerrainBounds bounds(image);
    // The observer is below the global maximum, but above the flat hemisphere.
    const Eigen::Vector3f axes(240, 233, 234);
    CHECK(bounds.clearance({-1, 0, 0}, 1.01f, axes, -6, 6, 2) > 1.9f);
    CHECK(bounds.clearance({1, 0, 0}, 1.01f, axes, -6, 6, 2) == 0.0f);
}

TEST_CASE("Terrain clearance excludes an adjacent ridge inside the bounding cone")
{
    auto image = flatMap();
    image.getPixelRow(56)[24] = std::byte{255};
    TerrainBounds bounds(image);
    const Eigen::Vector3f axes(240, 233, 234);
    auto direction = [](float lon)
    {
        constexpr float lat = std::numbers::pi_v<float> / 16.0f;
        return Eigen::Vector3f(std::cos(lat) * std::cos(lon), std::sin(lat), -std::cos(lat) * std::sin(lon));
    };
    CHECK(bounds.clearance(direction(0.34f), 0.996f, axes, -6, 2, 0.5f) == 0.5f);
    CHECK(bounds.clearance(direction(0.59f), 0.996f, axes, -6, 2, 0.5f) == 0.0f);
}

TEST_CASE("Terrain clearance below the datum distinguishes a valley from its walls")
{
    auto image = flatMap();
    image.getPixelRow(64)[17] = std::byte{255};
    TerrainBounds bounds(image);
    const Eigen::Vector3f axes(240, 233, 234);
    CHECK(bounds.clearance({1, 0, 0}, 0.996f, axes, -6, 2, 0.5f) > 0.4f);
    CHECK(bounds.clearance({1, 0, 0}, 1.0f, axes, -6, 2, 0.5f) == 0.5f);
    CHECK(bounds.clearance({1, 0, 0}, std::nextafter(1.0f, 2.0f), axes, -6, 2, 0.5f) == 0.5f);
    CHECK(bounds.clearance({1, 0, 0}, 0.99f, axes, -6, 2, 0.5f) == 0.0f);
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
