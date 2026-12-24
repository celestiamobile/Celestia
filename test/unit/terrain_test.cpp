// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numbers>
#include <utility>

#include <doctest.h>

#include <celengine/observer.h>
#include <celengine/render.h>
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

TEST_CASE("Terrain camera preserves ground clearance on a rotated ellipsoid")
{
    Body body(nullptr, "Terrain");
    body.setSemiAxes({ 6378.1366f, 6356.7519f, 6378.1366f });
    const double height = 0.00001;
    const double polar = body.getSemiAxes().y();
    const Eigen::Quaterniond spin(Eigen::AngleAxisd(0.7, Eigen::Vector3d::UnitY()));
    auto checkEye = [&](const Eigen::Vector3d& offset)
    {
        const Renderer::RenderProperties::TerrainCamera camera(body, spin, offset);
        CHECK(camera.axes == body.getSemiAxes());
        CHECK(std::abs((camera.eye.y() - 1.0) * polar - height) < 1e-9);
        CHECK(std::abs(camera.eye.x()) < 1e-12);
        CHECK(std::abs(camera.eye.z()) < 1e-12);
    };
    checkEye({ 0, polar + height, 0 });
    body.setGeometryOrientation(Eigen::Quaternionf(
        Eigen::AngleAxisf(std::numbers::pi_v<float> / 2, Eigen::Vector3f::UnitZ())));
    checkEye(spin.conjugate() * Eigen::Vector3d(polar + height, 0, 0));
}

TEST_CASE("Terrain windows reuse only overlapping pages of the same level")
{
    TerrainWindow old{3, 15, 2, 7};
    old.pages[0] = {0, 255};
    old.pages[5] = {20, 40};
    old.pages[15] = {30, 60};
    old.pendingPages.set(6);

    TerrainWindow same{3, 15, 2, 7};
    CHECK(same.reusePages(old).all());
    CHECK(same.pages.back().high == 60);

    TerrainWindow moved{3, 0, 3, 7};
    auto overlap = moved.reusePages(old);
    CHECK(overlap.count() == 9);
    CHECK(overlap[1]);
    CHECK(moved.pendingPages.to_ulong() == 2);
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
        old.pages[i] = {static_cast<float>(i), static_cast<float>(i)};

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
        TerrainRequest previous{{replacement}};
        TerrainWindow returning{3, x == 0 ? 1 : 3, 2, 7};
        previous.select(returning, nullptr, nullptr, 1, 0);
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
    TerrainRequest previous{{{3, 4, 2, 7}, &first, &surface}};
    TerrainWindow finer{4, 8, 4, 8};
    previous.select(finer, &second, &surface, 1, 0);
    CHECK(finer.level == 3);
    TerrainWindow coarse{3, 4, 2, 7};
    previous.select(coarse, &first, &surface, 1, 0);
    CHECK(coarse.level == 3);

    TerrainRequest shared;
    coarse.casterOnly = true;
    finer = {4, 8, 4, 8};
    shared.select(coarse, &first, &surface, 1, 0);
    CHECK(coarse.level == 0);
    shared.select(finer, &second, &surface, 1, 0);
    CHECK(finer.level == 4);
    coarse = {3, 4, 2, 7};
    coarse.casterOnly = true;
    shared.select(coarse, &first, &surface, 2, 1);
    CHECK(coarse.level == 4);

    TerrainRequest alone;
    for (int frame = 1; frame <= 3; ++frame)
    {
        TerrainWindow caster{3, 4, 2, 7};
        caster.casterOnly = true;
        alone.select(caster, &first, &surface, frame, frame - 1);
        CHECK(caster.level == (frame == 1 ? 0 : 3));
    }
}

TEST_CASE("Split terrain views keep caster pages until camera windows compete")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer first(settings), second(settings);
    TerrainRequest request;
    TerrainWindow expanded{5, 9, 0, 8};
    expanded.cameraX = 10;
    auto moving = expanded;
    moving.x = 8;
    moving.prioritizeCamera(expanded);
    CHECK(moving.x == 8);
    moving.prioritizeCamera({5, 20, 0, 8});
    CHECK(moving.x == 10);
    for (int frame = 1; frame <= 2; ++frame)
    {
        auto copy = expanded;
        request.select(copy, &first, nullptr, frame, frame - 1);
        request.select(copy, &second, nullptr, frame, frame - 1);
        CHECK(copy.x == 9);
    }
    for (bool reverse : {false, true})
    {
        TerrainRequest split;
        TerrainRequest compatible;
        TerrainRequest wider;
        TerrainRequest corner;
        for (int frame = 1; frame <= 3; ++frame)
        {
            TerrainWindow west{5, 63, 10, 8};
            TerrainWindow north{5, 0, 9, 8};
            west.cameraX = north.cameraX = 0;
            west.cameraY = north.cameraY = 10;
            west.cameraPages = north.cameraPages = 1u << 8; // Physical slot for (0, 10).
            corner.select(reverse ? north : west, &first, nullptr, frame, frame - 1);
            corner.select(reverse ? west : north, &second, nullptr, frame, frame - 1);
            if (frame > 1)
            {
                CHECK(west.x == 63);
                CHECK(west.y == 9);
                CHECK(north.address() == west.address());
                CHECK(west.cameraPages == (1u << 8));
                CHECK(north.cameraPages == west.cameraPages);
            }
            auto narrow = expanded;
            narrow.cameraPages = 0x4;
            TerrainWindow full{5, 10, 0, 8};
            full.cameraPages = 0xf;
            wider.select(reverse ? full : narrow, &first, nullptr, frame, frame - 1);
            wider.select(reverse ? narrow : full, &second, nullptr, frame, frame - 1);
            if (frame > 1)
            {
                CHECK(narrow.x == 10);
                CHECK(full.x == 10);
                full.total = full.pages[3] = {0, 255};
                CHECK(full.cameraWindow().pages[3].valid());
            }
            auto withCaster = expanded;
            TerrainWindow camera{5, 10, 0, 8};
            compatible.select(reverse ? camera : withCaster, &first, nullptr, frame, frame - 1);
            compatible.select(reverse ? withCaster : camera, &second, nullptr, frame, frame - 1);
            auto a = expanded;
            TerrainWindow b{5, 13, 0, 8};
            split.select(reverse ? b : a, &first, nullptr, frame, frame - 1);
            split.select(reverse ? a : b, &second, nullptr, frame, frame - 1);
            if (frame > 1)
            {
                CHECK(camera.x == 9);
                CHECK(withCaster.x == 9);
                CHECK(a.x == 10);
                CHECK(b.x == 10);
            }
        }

        // Three eyes, changing draw order, then the competing camera leaves.
        Observer third(settings);
        TerrainRequest group;
        for (int frame = 1; frame <= 6; ++frame)
        {
            auto a = expanded;
            auto b = expanded;
            b.y = 1;
            b.cameraY = 2;
            TerrainWindow c{5, 13, 0, 8};
            if ((frame % 2 == 0) == reverse)
                group.select(c, &third, nullptr, frame, frame - 1);
            group.select(a, &first, nullptr, frame, frame - 1);
            group.select(b, &second, nullptr, frame, frame - 1);
            if ((frame % 2 == 0) != reverse)
                group.select(c, &third, nullptr, frame, frame - 1);
            if (frame > 1)
            {
                CHECK(a.x == 10);
                CHECK(b.address() == a.address());
                CHECK(c.address() == a.address());
            }
        }
        for (int frame = 7; frame <= 8; ++frame)
        {
            auto a = expanded;
            group.select(a, &first, nullptr, frame, frame - 1);
            if (frame == 8)
                CHECK(a.x == 9);
        }
    }
}

TEST_CASE("Shared rolling terrain pages retain each eye's fade center")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer first(settings), second(settings);
    TerrainRequest request;
    TerrainWindow left{3, 4, 2, 7, 0.01f, 0.99f};
    TerrainWindow right{3, 4, 2, 7, 0.99f, 0.01f};
    request.select(left, &first, nullptr, 1, 0);
    request.select(right, &second, nullptr, 1, 0);
    CHECK(right.offsetX == 0.99f);
    CHECK(right.offsetY == 0.01f);
}

TEST_CASE("A returning terrain view supersedes its previous request after a finer view")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer wide(settings), close(settings);
    Surface surface;
    TerrainRequest request;
    TerrainWindow away{3, 0, 2, 7};
    request.select(away, &wide, &surface, 1, 0);
    TerrainWindow finer{4, 8, 4, 8};
    // Resource frames advance per view, not per display group.
    auto skipped = request;
    skipped.select(finer, &close, &surface, 5, 3);
    CHECK(finer.level == 4);
    finer = {4, 8, 4, 8};
    request.select(finer, &close, &surface, 5, 1);
    CHECK(finer.address() == away.address());
    TerrainWindow returning{3, 3, 2, 7};
    request.select(returning, &wide, &surface, 5, 1);
    CHECK(returning.x == 3);
    finer = {4, 8, 4, 8};
    request.select(finer, &close, &surface, 5, 1);
    CHECK(finer.x == 3);
}

TEST_CASE("Three terrain views keep one survey across frames until the coarse view leaves")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer first(settings), second(settings), third(settings);
    Surface surface;
    for (auto* wide : {&first, &second, &third})
    {
        TerrainRequest request;
        for (int frame = 1; frame <= 3; ++frame)
        {
            for (auto* eye : {&first, &second, &third})
            {
                TerrainWindow view{eye == wide ? 3 : 4};
                request.select(view, eye, &surface, frame, frame - 1);
                if (frame > 1)
                    CHECK(view.level == 3);
            }
        }
        auto* close = wide == &first ? &second : &first;
        TerrainWindow view{4};
        request.select(view, close, &surface, 4, 3);
        view = {4};
        request.select(view, close, &surface, 5, 4);
        CHECK(view.level == 4);
    }
}

TEST_CASE("Two surfaces sharing a height map settle on one window for the same observer")
{
    Observer observer(std::make_shared<ObserverSettings>());
    Surface first, second;
    TerrainRequest previous;
    std::uint64_t frame = 0;
    for (int x : {1, 8, 1, 8})
    {
        TerrainWindow view{3, x, 2, 7};
        previous.select(view, &observer, x == 1 ? &first : &second, frame + 1, frame);
        ++frame;
        CHECK(view.x == 1);
        CHECK(previous.current.window.x == x);
    }
    TerrainWindow moving{3, 9, 2, 7};
    previous.select(moving, &observer, &second, frame + 1, frame);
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
    Surface otherSurface;
    CHECK(warm > retained(lod.select(view, nullptr, &otherSurface)));
}

namespace
{
struct SurveyFixture
{
    TerrainBounds bounds{flatMap()};
    celestia::math::Frustum frustum{1.5f, 1.0f, 0.01f, 10.0f};
    TerrainView view{bounds, frustum, {0.989f, 0, 0}, 1.0e-7f, 0, 0.001f, 0};
    TerrainLOD lod;

    SurveyFixture()
    {
        Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
        transform(2, 3) = 4.0f;
        frustum.transform(transform);
        view.detail = {1, 0, 0, 7};
        view.detail.total = {0, 255};
        view.detail.pages.fill(view.detail.total);
        view.detail.anchored = true;
        view.preferredDepth = 0.949f;
    }
};
}

TEST_CASE_FIXTURE(SurveyFixture, "A rolling height window retains distant parent relief")
{
    view.eye.setZero();
    view.pixelSize = 0.001f;
    view.high = 0.05f;
    TerrainWindow parent{2, 6, 0, 4};
    parent.anchored = true;
    parent.total = {0, 255};
    parent.pages.fill(parent.total);
    view.fallback = &parent;
    view.detail = {3, 0, 0, 5};
    view.detail.total = {0, 255};
    view.detail.pages.fill(view.detail.total);
    const auto& patches = lod.select(view);
    // West of the seam only the parent has data; east of it keep the fine mesh.
    CHECK(std::any_of(patches.begin(), patches.end(), [](const auto& p)
    {
        return p.level == 4 && p.x == 30;
    }));
    CHECK(std::any_of(patches.begin(), patches.end(), [](const auto& p)
    {
        return p.level == 5 && p.x == 2;
    }));
}

TEST_CASE_FIXTURE(SurveyFixture, "Competing relief preserves settled terrain until a full grid level is gained")
{
    view.eye.setZero();
    view.minLevel = 4;
    view.pixelSize = 0.00004f;
    view.preferredDepth = 6.0f;
    view.detail.maxLevel = 5;
    auto parent = view.detail;
    SUBCASE("Fixed survey") {}
    SUBCASE("Outside the rolling window")
    {
        view.fallback = &parent;
        view.detail = {5, 0, 0, 5};
        view.detail.total = {128, 128};
        view.detail.pages.fill(view.detail.total);
    }
    auto& survey = view.fallback ? parent : view.detail;
    // Keep the flat base (128) inside each page's elevation range.
    survey.pages.fill({88, 168});
    survey.pages[5] = {78, 178};
    auto settled = [&]()
    {
        const auto& patches = lod.select(view);
        return std::count_if(patches.begin(), patches.end(), [](const TerrainPatch& p)
        {
            return p.level == 5 && p.x >= 18 && p.x < 30 && p.y >= 18 && p.y < 30 && (p.morph & 7) == 0;
        });
    };
    const auto before = settled();
    REQUIRE(before > 0);
    survey.pages.fill({48, 208});
    survey.pages[5] = {78, 178};
    CHECK(settled() == before);
    survey.pages[5] = {103, 153};
    CHECK(settled() < before);
}

TEST_CASE_FIXTURE(SurveyFixture, "A scrolling window eases distant parent splits and merges")
{
    bounds.levels.resize(2);
    view.eye.setZero();
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.minLevel = 2;
    view.preferredDepth = 3.0f;
    auto parent = view.detail;
    parent.maxLevel = 2;
    view.fallback = &parent;
    view.detail = {3, 0, 0, 3};
    view.detail.total = {0, 255};
    view.detail.pages.fill(view.detail.total);
    lod.select(view);

    ++view.detail.x;
    parent.maxLevel = 3;
    auto checkWestWeight = [&](unsigned int weight)
    {
        const auto& patches = lod.select(view);
        auto it = std::find_if(patches.begin(), patches.end(), [](const TerrainPatch& p)
        {
            return p.level == 3 && p.x == 12 && p.y == 2;
        });
        REQUIRE(it != patches.end());
        CHECK((it->morph & 7) == weight);
    };
    checkWestWeight(7);
    SUBCASE("Scroll at the same resolution") { ++view.detail.x; }
    SUBCASE("Zoom into a finer rolling window")
    {
        ++view.detail.level;
        ++view.detail.maxLevel;
    }
    SUBCASE("Zoom out to the parent and back")
    {
        const auto rolling = view.detail;
        view.detail = parent;
        view.fallback = nullptr;
        checkWestWeight(6);
        view.detail = rolling;
        view.fallback = &parent;
        checkWestWeight(5);
        return;
    }
    checkWestWeight(6);
    parent.maxLevel = 2;
    checkWestWeight(7);
}

TEST_CASE_FIXTURE(SurveyFixture, "Parent peaks do not force flat detail to its finest level")
{
    view.eye.setZero();
    view.pixelSize = 0.001f;
    view.high = 0.05f;
    TerrainWindow parent{1, 0, 0, 3};
    parent.anchored = true;
    parent.total = {0, 255};
    parent.pages.fill(parent.total);
    view.fallback = &parent;
    view.detail = {3, 0, 0, 7};
    view.detail.total = {128, 128};
    view.detail.pages.fill(view.detail.total);
    const auto& patches = lod.select(view);
    REQUIRE_FALSE(patches.empty());
    CHECK(std::any_of(patches.begin(), patches.end(), [](const auto& p) { return p.level == 5; }));
    CHECK(std::none_of(patches.begin(), patches.end(), [](const auto& p) { return p.level > 5; }));

    // Above the flat page but below the parent peak, the radial gap is
    // still positive. Curvature alone should not exhaust the mesh budget.
    view.eye = Eigen::Vector3f(1, 0, -1).normalized() * 1.03f;
    view.detail.y = 2;
    view.detail.offsetX = view.detail.offsetY = 0.5f;
    const auto& close = lod.select(view);
    auto underEye = std::find_if(close.begin(), close.end(), [](const auto& p)
    {
        return p.level >= 2 && p.x == (1 << (p.level - 2)) && p.y == (1 << (p.level - 1));
    });
    REQUIRE(underEye != close.end());
    CHECK(underEye->level == 6);
}

TEST_CASE_FIXTURE(SurveyFixture, "Sharing an atlas does not transfer the wide camera's refinement mode")
{
    auto settings = std::make_shared<ObserverSettings>();
    Observer first(settings), second(settings), third(settings);
    Surface surface;
    auto& wide = view;
    REQUIRE(lod.select(wide, &first).size() == 512);

    TerrainRequest request{{wide.detail, &first, &surface}};
    TerrainView close = wide;
    close.detail = {2, 0, 0, 8};
    close.preferredDepth = 2.0f;
    request.select(close.detail, &second, &surface, 1, 0);
    REQUIRE(close.detail.address() == wide.detail.address());
    CHECK(lod.select(close, &second).size() > 512);
    for (float depth : {0.951f, 0.949f, 1.0f})
    {
        wide.preferredDepth = depth;
        CHECK(lod.select(wide, &first).size() == 512);
        CHECK(lod.select(close, &second).size() > 512);
        CHECK(lod.select(close, &third).size() > 512);
    }
    close.preferredDepth = 0.951f;
    CHECK(lod.select(close, &second).size() == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "Alternating surfaces retain independent survey recovery margins")
{
    Surface first, second;
    view.eye.setZero();
    view.minLevel = 4;
    view.detail.maxLevel = 5;
    view.pixelSize = 0.0001f;
    REQUIRE(lod.select(view, nullptr, &first).size() == 512);

    // Flatten six page interiors so the next layer fits, but without
    // enough spare capacity to restore a previously rejected layer.
    std::fill_n(view.detail.pages.begin(), 6, TerrainRange{128, 128});
    CHECK(lod.select(view, nullptr, &second).size() > 512);
    CHECK(lod.select(view, nullptr, &first).size() == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "Incoming survey relief does not evict a layer from resident pages")
{
    view.eye.setZero();
    view.minLevel = 4;
    view.detail.maxLevel = 5;
    view.pixelSize = 0.0001f;
    view.detail.total = {128, 195};
    view.detail.pages.fill(view.detail.total);
    std::fill_n(view.detail.pages.begin(), 5, TerrainRange{});
    view.detail.pendingPages = 0x1f;
    for (int i = 0; i < 5; ++i)
    {
        view.detail.pending = true;
        CHECK(lod.select(view).size() == 512);
        view.detail.total = {0, 255};
        view.detail.pages[i] = view.detail.total;
        view.detail.pendingPages.reset(i);
    }
    view.detail.pending = false;
    CHECK(lod.select(view).size() == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "Wide survey views retain a complete refinement layer at the budget limit")
{
    SUBCASE("Budget exhausted after several complete layers") { view.minLevel = 1; }
    SUBCASE("Budget exhausted on the first layer beyond the material grid") { view.minLevel = 4; }
    view.materialLevel = view.minLevel;
    // The whole sphere fits at depth four (512 leaves), but not five (2048).
    for (float z : {-0.0001f, 0.0001f, 0.0f})
    {
        view.eye.z() = z;
        const auto& patches = lod.select(view);
        REQUIRE(patches.size() == 512);
        CHECK(std::all_of(patches.begin(), patches.end(), [](const TerrainPatch& patch)
        {
            return patch.level == 4 && patch.stitch == 0;
        }));
    }
    view.materialLevel = 5;
    for (float depth : {0.951f, 0.949f, 1.0f})
    {
        view.preferredDepth = depth;
        CHECK(lod.select(view).size() == 512);
    }
    auto countAt = [&](float depth)
    {
        view.preferredDepth = depth;
        return lod.select(view).size();
    };
    auto before = countAt(1.049f);
    auto after = countAt(1.051f);
    CHECK(before > 512);
    CHECK(after >= before);
    CHECK(after - before < 12);
    CHECK(countAt(1.25f) > after);
    CHECK(countAt(1.051f) == after);
    CHECK(countAt(1.0f) == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "Survey splits ease in without opening shared edges")
{
    view.eye.setZero();
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 5;
    view.minLevel = 4;
    REQUIRE(lod.select(view).size() == 512);
    view.preferredDepth = 1.025f;
    const auto split = lod.select(view);
    REQUIRE(split.size() > 512);
    auto fading = [](const TerrainPatch& p) { return (p.morph & 7) != 0; };
    REQUIRE(std::any_of(split.begin(), split.end(), fading));

    auto edgeWeight = [](const TerrainPatch& p, int edge) { return (p.morph >> (3 * (edge + 1))) & 7; };
    bool shared = false;
    for (const auto& p : split)
    {
        if (!fading(p))
            continue;
        for (int edge = 0; edge < 4; ++edge)
        {
            if (p.stitch & (1 << edge))
            {
                CHECK(edgeWeight(p, edge) == 0);
                continue;
            }
            int cols = 2 << p.level;
            int x = (p.x + (edge == 1) - (edge == 0) + cols) % cols;
            int y = p.y + (edge == 3) - (edge == 2);
            auto other = std::find_if(split.begin(), split.end(), [&](const TerrainPatch& q)
            {
                return p.level == q.level && x == q.x && y == q.y;
            });
            if (other != split.end())
            {
                shared = true;
                CHECK(edgeWeight(p, edge) == edgeWeight(*other, edge ^ 1));
                CHECK(edgeWeight(p, edge) > 0);
            }
        }
    }
    CHECK(shared);
    SUBCASE("Alternating surfaces advance only their own transitions")
    {
        Surface other;
        const auto& fresh = lod.select(view, nullptr, &other);
        CHECK(std::none_of(fresh.begin(), fresh.end(), fading));
        const auto& resumed = lod.select(view);
        CHECK(std::any_of(resumed.begin(), resumed.end(), [](const auto& p) { return (p.morph & 7) == 6; }));
    }
    SUBCASE("A skipped display group discards the old split")
    {
        view.displayFrame = 5;
        view.previousFrame = 3;
        const auto& fresh = lod.select(view);
        CHECK(std::none_of(fresh.begin(), fresh.end(), fading));
    }
    SUBCASE("A stationary view settles")
    {
        for (int i = 0; i < 7; ++i)
            lod.select(view);
        const auto& settled = lod.select(view);
        CHECK(std::none_of(settled.begin(), settled.end(), fading));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A lateral camera cut at constant survey depth does not queue transitions")
{
    view.preferredDepth = 1.1f;
    view.shadows = true;
    REQUIRE(lod.select(view).size() > 512);
    view.eye.x() = -view.eye.x();
    const auto& patches = lod.select(view);
    REQUIRE(patches.size() > 512);
    CHECK(std::none_of(patches.begin(), patches.end(), [](const auto& p) { return p.morph != 0; }));
}

TEST_CASE_FIXTURE(SurveyFixture, "Only shadowed survey refinements need a ray budget")
{
    view.eye.setZero();
    view.shadows = true;
    view.minLevel = 4;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 5;
    REQUIRE(lod.select(view).size() == 512);
    view.preferredDepth = 1.2f;
    const auto target = TerrainLOD{}.select(view).size();
    REQUIRE(target > 512 + 32 * 3);
    SUBCASE("Without a shadow-casting light no ray budget is needed")
    {
        view.shadows = false;
        CHECK(lod.select(view).size() == target);
    }
    SUBCASE("With terrain shadows the available detail is reached in stages")
    {
        std::size_t count = 512;
        for (int i = 0; i < 20 && count < target; ++i)
        {
            const auto& patches = lod.select(view);
            CHECK(patches.size() >= count);
            CHECK(patches.size() <= count + 32 * 3);
            count = patches.size();
        }
        CHECK(count == target);
    }
    SUBCASE("Reversing several waves of splits respects the merge budget")
    {
        for (int i = 0; i < 3; ++i)
            lod.select(view);
        view.preferredDepth = 1.0f;
        const auto& patches = lod.select(view);
        CHECK(std::count_if(patches.begin(), patches.end(), [](const auto& p)
        {
            return (p.morph & 7) != 0;
        }) <= 32 * 4);
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Shadowed survey patches retire gradually when the partial layer budget shrinks")
{
    view.eye.setZero();
    view.shadows = true;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 5;
    view.minLevel = 4;
    view.preferredDepth = 1.01f;
    const auto fine = lod.select(view);
    REQUIRE(fine.size() > 512);
    view.preferredDepth = 1.0f;
    auto checkStep = [&](unsigned int step)
    {
        const auto& patches = lod.select(view);
        REQUIRE(patches.size() == fine.size());
        CHECK(std::all_of(patches.begin(), patches.end(), [step](const TerrainPatch& p)
        {
            return p.level == 4 || (p.morph & 7) == step;
        }));
    };
    for (unsigned int step = 1; step <= 3; ++step)
        checkStep(step);
    SUBCASE("A renewed split continues from the current shadow geometry")
    {
        view.preferredDepth = 1.01f;
        const auto& resumed = lod.select(view);
        CHECK(std::any_of(resumed.begin(), resumed.end(), [](const TerrainPatch& p)
        {
            return p.level == 5 && (p.morph & 7) == 2;
        }));
    }
    SUBCASE("Retirement completes")
    {
        for (unsigned int step = 4; step < 8; ++step)
            checkStep(step);
        CHECK(lod.select(view).size() == 512);
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Culled siblings keep pace when a shadow transition reverses")
{
    Eigen::Matrix4f shift = Eigen::Matrix4f::Identity();
    shift(0, 3) = 3.7f;
    frustum.transform(shift);
    view.eye.setZero();
    view.shadows = true;
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.maxLevel = 2;
    lod.select(view);
    view.detail.maxLevel = 3;
    lod.select(view);
    const auto fine = lod.select(view);
    auto partial = std::find_if(fine.begin(), fine.end(), [&](const auto& p)
    {
        return p.level == 3 && (p.morph & 7) == 6 &&
               std::count_if(fine.begin(), fine.end(), [&](const auto& q)
               {
                   return q.level == 3 && q.x / 2 == p.x / 2 && q.y / 2 == p.y / 2;
               }) < 4;
    });
    REQUIRE(partial != fine.end());
    view.detail.maxLevel = 2;
    const auto& merging = lod.select(view);
    CHECK(merging.size() == fine.size());
    CHECK(std::any_of(merging.begin(), merging.end(), [&](const auto& p)
    {
        return p.level == 3 && p.x == partial->x && p.y == partial->y && (p.morph & 7) == 7;
    }));
}

TEST_CASE_FIXTURE(SurveyFixture, "Reversing a split at a missing page cannot restore rejected fine detail")
{
    view.eye.setZero();
    view.shadows = true;
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.pages[0] = {};
    view.detail.maxLevel = 2;
    REQUIRE(lod.select(view).size() == 32);
    view.detail.maxLevel = 3;
    const auto& split = lod.select(view);
    REQUIRE(std::any_of(split.begin(), split.end(), [](const auto& p)
    {
        return p.level == 3 && p.x == 3 && p.y == 2 && (p.morph & 7) == 7;
    }));
    SUBCASE("Reversing immediately")
    {
        view.detail.maxLevel = 2;
        CHECK(lod.select(view).size() == 32);
    }
    SUBCASE("Reversing after settlement")
    {
        for (int i = 0; i < 7; ++i)
            lod.select(view);
        view.pixelSize = 0.1f;
        for (int i = 0; i < 6; ++i)
        {
            const auto& merging = lod.select(view);
            CHECK(std::any_of(merging.begin(), merging.end(), [](const auto& p)
            {
                return p.level == 2 && p.x == 1 && p.y == 1;
            }));
        }
        view.pixelSize = 0.004f;
        const auto& resumed = lod.select(view);
        CHECK(std::any_of(resumed.begin(), resumed.end(), [](const auto& p)
        {
            return p.level == 3 && p.x == 3 && p.y == 2 && (p.morph & 7) == 7;
        }));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Further survey refinement waits for inherited vertices to settle")
{
    float depthStep = 0.0f;
    SUBCASE("Steady survey depth") { depthStep = 0.0f; }
    SUBCASE("Depth estimate jumps beyond the handoff")
    {
        view.preferredDepth = 16.0f;
        depthStep = 1.0f;
    }
    view.eye.setZero();
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.maxLevel = 2;
    REQUIRE(lod.select(view).size() == 32);
    view.detail.maxLevel = 4;
    for (unsigned int remaining = 7; remaining > 0; --remaining)
    {
        view.preferredDepth += depthStep;
        const auto& patches = lod.select(view);
        REQUIRE(patches.size() == 128);
        CHECK(std::all_of(patches.begin(), patches.end(), [remaining](const auto& p)
        {
            return p.level == 3 && (p.morph & 7) == remaining;
        }));
    }
    const auto& finer = lod.select(view);
    CHECK(finer.size() == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "A zoom cut beyond the survey handoff immediately selects the finer mesh")
{
    view.eye.setZero();
    view.minLevel = 2;
    view.high = 0.05f;
    view.detail.maxLevel = 4;
    view.pixelSize = 0.05f;
    view.preferredDepth = 16.0f;
    REQUIRE(lod.select(view).size() == 32);
    view.pixelSize = 0.004f;
    view.preferredDepth = 19.64f;
    CHECK(lod.select(view).size() == 512);
}

TEST_CASE_FIXTURE(SurveyFixture, "A descent across fine patches resets the mesh even within one survey tile")
{
    view.detail = {4, 30, 6, 10};
    view.detail.total = {0, 255};
    view.detail.pages.fill(view.detail.total);
    view.detail.anchored = true;
    view.shadows = true;
    view.pixelSize = 0.0001f;
    view.eye = {1.04f, 0, 0};
    view.preferredDepth = 6.0f;
    lod.select(view);
    view.eye.x() = 1.0004f;
    view.preferredDepth = 12.64f;
    const auto& patches = lod.select(view);
    CHECK(std::none_of(patches.begin(), patches.end(), [](const auto& p) { return p.morph != 0; }));
}

TEST_CASE_FIXTURE(SurveyFixture, "A finer survey atlas does not restart wide-view refinement")
{
    view.shadows = true;
    view.preferredDepth = 2.0f;
    const auto before = lod.select(view);
    view.detail.level = 2;
    view.detail.parentLevels = 1;
    ++view.detail.maxLevel;
    const auto& after = lod.select(view);
    auto nearest = [](const auto& patches)
    {
        return std::count_if(patches.begin(), patches.end(), [](const auto& p) { return p.level >= 7; });
    };
    REQUIRE(nearest(before) > 0);
    CHECK(nearest(after) > 0.95 * nearest(before));
}

TEST_CASE_FIXTURE(SurveyFixture, "Pulling back retires the finest survey grid before its atlas changes")
{
    view.eye.setZero();
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.level = 2;
    view.detail.parentLevels = 1;
    view.detail.maxLevel = 4;
    view.preferredDepth = 2.9f;
    auto finestWeights = [&]()
    {
        std::array<unsigned int, 32 * 16> weights;
        weights.fill(8); // A missing level-four patch has reached its parent.
        for (const auto& patch : lod.select(view))
        {
            if (patch.level == 4)
                weights[patch.y * 32 + patch.x] = patch.morph & 7;
        }
        return weights;
    };
    SUBCASE("Steady pullback")
    {
        SUBCASE("With shadows") { view.shadows = true; }
        SUBCASE("Without shadows") { view.shadows = false; }
        auto previous = finestWeights();
        REQUIRE(std::count(previous.begin(), previous.end(), 0u) > 128);
        for (int frame = 1; frame <= 95; ++frame)
        {
            view.preferredDepth = 2.9f - frame * 0.01f;
            auto weights = finestWeights();
            CHECK(std::equal(weights.begin(), weights.end(), previous.begin(), [](auto now, auto old)
            {
                return now >= old && now <= old + 1;
            }));
            previous = weights;
        }
        CHECK(std::all_of(previous.begin(), previous.end(), [](auto weight) { return weight == 8; }));
    }
    SUBCASE("Small oscillations inside the atlas hysteresis band do not cycle the mesh")
    {
        view.preferredDepth = 2.04f;
        finestWeights();
        for (int i = 1; i <= 8; ++i)
        {
            view.preferredDepth = 2.04f - i * 0.01f;
            finestWeights();
        }
        const auto low = finestWeights();
        for (int i = 1; i <= 8; ++i)
        {
            view.preferredDepth = 1.96f + i * 0.01f;
            finestWeights();
        }
        CHECK(finestWeights() == low);
    }
    SUBCASE("Returning to the original view restores full detail")
    {
        view.shadows = true;
        auto original = finestWeights();
        view.preferredDepth = 2.70f;
        REQUIRE(finestWeights() != original);
        view.preferredDepth = 2.90f;
        for (int i = 0; i < 16; ++i)
            lod.select(view);
        CHECK(finestWeights() == original);
    }
    SUBCASE("Small reversals above the atlas band do not restart shadowed splits")
    {
        view.shadows = true;
        view.preferredDepth = 2.12f;
        finestWeights();
        view.preferredDepth = 2.10f;
        auto before = finestWeights();
        view.preferredDepth = 2.12f;
        auto after = finestWeights();
        CHECK(std::equal(before.begin(), before.end(), after.begin(), [](auto old, auto now)
        {
            return now >= old;
        }));
    }
    SUBCASE("Pullback during shadowed refinement")
    {
        view.shadows = true;
        view.preferredDepth = 2.16f;
        view.detail.maxLevel = 3;
        lod.select(view);
        view.detail.maxLevel = 4;
        for (int i = 0; i < 4; ++i)
            lod.select(view);
        auto before = finestWeights();
        REQUIRE(std::count_if(before.begin(), before.end(), [](auto w) { return w > 0 && w < 7; }) > 128);
        view.preferredDepth = 2.14f;
        auto after = finestWeights();
        CHECK(std::equal(before.begin(), before.end(), after.begin(), [](auto old, auto now)
        {
            return old == 8 || now + 1 == old;
        }));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Unshadowed adaptive patches ease a merge and its reversal")
{
    view.eye.setZero();
    view.preferredDepth = 8.0f;
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.maxLevel = 3;
    REQUIRE(lod.select(view).size() == 128);
    view.detail.maxLevel = 2;
    for (unsigned int weight : {1u, 2u, 1u})
    {
        const auto& patches = lod.select(view);
        REQUIRE(patches.size() == 128);
        CHECK(std::all_of(patches.begin(), patches.end(), [weight](const auto& p)
        {
            return p.level == 3 && (p.morph & 7) == weight;
        }));
        if (weight == 2)
            view.detail.maxLevel = 3;
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A two-level merge retires the finest grid before its parent")
{
    frustum = celestia::math::Frustum(0.06f, 1.0f, 0.01f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 4.0f;
    frustum.transform(transform);
    view.eye.setZero();
    view.preferredDepth = 8.0f;
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.maxLevel = 4;
    auto checkGrid = [&](int level, unsigned int weight)
    {
        const auto& patches = lod.select(view);
        REQUIRE_FALSE(patches.empty());
        CHECK(std::all_of(patches.begin(), patches.end(), [&](const auto& p)
        {
            return p.level == level && (p.morph & 7) == weight;
        }));
    };
    checkGrid(4, 0);
    view.detail.maxLevel = 2;
    for (unsigned int weight = 1; weight <= 7; ++weight)
        checkGrid(4, weight);
    for (unsigned int weight = 0; weight <= 7; ++weight)
        checkGrid(3, weight);
    checkGrid(2, 0);
}

TEST_CASE_FIXTURE(SurveyFixture, "Stationary intermediate grids do not consume the merge fade budget")
{
    view.eye.setZero();
    view.shadows = true;
    view.preferredDepth = 8.0f;
    view.minLevel = 2;
    view.pixelSize = 0.004f;
    view.high = 0.05f;
    view.detail.maxLevel = 4;
    auto previous = lod.select(view);
    REQUIRE(previous.size() == 512);
    view.detail.maxLevel = 2;
    for (int frame = 0; frame < 48 && previous.size() > 32; ++frame)
    {
        const auto& patches = lod.select(view);
        CHECK(std::count_if(patches.begin(), patches.end(), [](const auto& p)
        {
            return (p.morph & 7) != 0;
        }) <= 32 * 4);
        REQUIRE(std::all_of(previous.begin(), previous.end(), [&](const auto& p)
        {
            return (p.morph & 7) == 7 || std::any_of(patches.begin(), patches.end(), [&](const auto& q)
            {
                return q.level == p.level && q.x == p.x && q.y == p.y;
            });
        }));
        previous = patches;
    }
    CHECK(previous.size() == 32);
}

TEST_CASE_FIXTURE(SurveyFixture, "A balancing morph cannot borrow the last quartet from its requesting split")
{
    view.eye = {0.05f, 0.1f, 1.01f};
    view.preferredDepth = 8.0f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 5;
    lod.select(view);

    // The last split needs a coarser neighbor to refine first. Keep
    // that neighbor intact while only one of the two quartets fits.
    view.detail.maxLevel = 8;
    for (int frame = 0; frame < 18; ++frame)
    {
        view.eye.x() += 0.001f;
        const auto& patches = lod.select(view);
        if (frame < 15)
            continue;
        CHECK(std::any_of(patches.begin(), patches.end(), [](const auto& p)
        {
            return p.level == 6 && p.x == 100 && p.y == 34;
        }));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Brief budget pressure does not reverse a nearly settled split")
{
    view.eye = {0.09f, 0.1f, 1.01f};
    view.preferredDepth = 8.0f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 5;
    lod.select(view);
    view.detail.maxLevel = 8;
    for (int frame = 0; frame < 8; ++frame)
    {
        view.eye.x() += 0.001f;
        const auto& patches = lod.select(view);
        // The second patch is still eligible after a higher-priority
        // balancing chain fails to fit beside the reserved splits.
        for (const auto& [x, y] : {std::pair{92, 24}, std::pair{90, 25}})
        {
            CHECK(std::any_of(patches.begin(), patches.end(), [=](const auto& p)
            {
                return p.level == 6 && p.x == x && p.y == y && (p.morph & 7) == 7u - frame;
            }));
        }
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A displaced first-draw split is not a completed merge")
{
    view.eye = {0.01f, 0.1f, 1.01f};
    view.preferredDepth = 8.0f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 7;
    lod.select(view);
    view.detail.maxLevel = 8;
    for (unsigned int weight : {7u, 6u})
    {
        const auto& patches = lod.select(view);
        CHECK(std::any_of(patches.begin(), patches.end(), [weight](const auto& p)
        {
            return p.level == 8 && p.x == 366 && p.y == 110 && (p.morph & 7) == weight;
        }));
        view.eye.x() += 0.03f;
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A base height image eases refinement without a survey window")
{
    view.detail = {};
    int level = 3;
    float pixelSize = 0.00145f;
    SUBCASE("Root refinement")
    {
        view.eye = {10.0f, 0, 0};
        view.high = 0.01f;
        view.pixelSize = 0.0016f;
        pixelSize = 0.0013f;
        level = 1;
    }
    SUBCASE("Deeper refinement")
    {
        view.eye.setZero();
        view.pixelSize = 0.002f;
    }
    lod.select(view);
    view.pixelSize = pixelSize;
    for (int weight = 7; weight >= 0; --weight)
    {
        const auto& patches = lod.select(view);
        REQUIRE_FALSE(patches.empty());
        CHECK(std::all_of(patches.begin(), patches.end(), [weight, level](const TerrainPatch& p)
        {
            return p.level == level && (p.morph & 7) == weight;
        }));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A sudden descent to a base height image selects the close mesh immediately")
{
    view.detail = {};
    view.preferredDepth = 0.0f;
    view.pixelSize = 0.001f;
    view.eye = {1.5f, 0, 0};
    float destination = 1.01f;
    SUBCASE("Descent from orbit") {}
    SUBCASE("Descent toward a peak")
    {
        view.high = 0.003f;
        view.minLevel = 3;
        for (auto& layer : bounds.levels)
            std::fill(layer.begin(), layer.end(), TerrainRange{0, 255});
        view.eye.x() = 1.004f;
        SUBCASE("Above the local maximum") { destination = 1.00301f; }
        SUBCASE("Below a nearby peak") { destination = 1.00299f; }
    }
    SUBCASE("Descent below the global relief range")
    {
        view.high = 0.003f;
        view.materialLevel = 12;
        view.minLevel = 3;
        for (auto& layer : bounds.levels)
            std::fill(layer.begin(), layer.end(), TerrainRange{0, 0});
        view.eye.x() = 1.001f;
        destination = 1.00001f;
    }
    lod.select(view);
    view.eye.x() = destination;
    const auto& patches = lod.select(view);
    TerrainLOD fresh;
    CHECK(patches.size() == fresh.select(view).size());
    CHECK(std::none_of(patches.begin(), patches.end(), [](const TerrainPatch& p) { return p.morph != 0; }));
}

TEST_CASE_FIXTURE(SurveyFixture, "Smooth flight near a base height maximum preserves an active fade")
{
    view.detail = {};
    view.high = 0.003f;
    for (auto& layer : bounds.levels)
        std::fill(layer.begin(), layer.end(), TerrainRange{0, 255});
    view.eye = {1.0030005f, 0, 0};
    view.pixelSize = 0.001f;
    lod.select(view);
    view.materialLevel = 12;
    const auto& first = lod.select(view);
    REQUIRE(std::any_of(first.begin(), first.end(), [](const auto& p) { return (p.morph & 7) == 7; }));
    SUBCASE("Lateral motion") { view.eye.z() += 0.000006f; }
    SUBCASE("Crossing the local maximum") { view.eye.x() -= 0.000001f; }
    const auto& next = lod.select(view);
    CHECK(std::any_of(next.begin(), next.end(), [](const auto& p) { return (p.morph & 7) == 6; }));
}

TEST_CASE_FIXTURE(SurveyFixture, "A lateral cut across many base patches immediately resolves the destination")
{
    view.detail = {};
    view.pixelSize = 0.001f;
    float distance = 1.00051f;
    float angle = 0.04f;
    SUBCASE("Flat cell") {}
    SUBCASE("Fine tiled imagery")
    {
        distance = 1.0105f;
        view.materialLevel = 11;
    }
    SUBCASE("Below a nearby peak")
    {
        for (auto& layer : bounds.levels)
            std::fill(layer.begin(), layer.end(), TerrainRange{0, 255});
        distance = 1.00099f;
        angle = 0.01f;
    }
    view.eye = {distance, 0, 0};
    view.eye = Eigen::AngleAxisf(angle, Eigen::Vector3f::UnitY()) * view.eye;
    lod.select(view);
    view.eye = {distance, 0, 0};
    TerrainLOD fresh;
    CHECK(lod.select(view).size() == fresh.select(view).size());
}

TEST_CASE_FIXTURE(SurveyFixture, "Base image reversals retain fading quartets within the shadow budget")
{
    view.detail = {};
    view.eye.setZero();
    auto refine = [&](int frames = 4)
    {
        view.pixelSize = 0.00031f;
        lod.select(view);
        view.pixelSize = 0.00024f;
        for (int i = 0; i < frames; ++i)
            lod.select(view);
    };
    SUBCASE("Shadows enabled while the parent grid is closer")
    {
        for (int frames = 1; frames <= 3; ++frames)
        {
            lod = TerrainLOD{};
            view.shadows = false;
            refine(frames);
            view.shadows = true;
            const auto& patches = lod.select(view);
            CHECK(patches.size() == 128 + 32 * 3);
            CHECK(std::all_of(patches.begin(), patches.end(), [frames](const TerrainPatch& p)
            {
                return p.level == 3 || (p.level == 4 && (p.morph & 7) == 7 - frames);
            }));
        }
    }
    SUBCASE("Shadows enabled throughout")
    {
        view.shadows = true;
        refine();
        view.pixelSize = 0.00031f;
        // Only the last wave (weight 7) can retire in one step.
        CHECK(lod.select(view).size() >= 512 - 32 * 3);
    }
    SUBCASE("Shadows change during the transition")
    {
        refine();
        SUBCASE("During refinement") {}
        SUBCASE("On reversal") { view.pixelSize = 0.00031f; }
        SUBCASE("During the merge")
        {
            view.pixelSize = 0.00031f;
            const auto& patches = lod.select(view);
            REQUIRE(patches.size() == 512);
            CHECK(std::all_of(patches.begin(), patches.end(), [](const TerrainPatch& p)
            {
                return p.level == 4 && (p.morph & 7) == 5;
            }));
        }
        view.shadows = true;
        const auto& shadowed = lod.select(view);
        CHECK(std::count_if(shadowed.begin(), shadowed.end(), [](const TerrainPatch& p)
        {
            return (p.morph & 7) != 0;
        }) <= 32 * 4);
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A growing partial survey layer keeps its newly refined patches")
{
    view.eye = {1.01f, 0.1f, 0.0f};
    view.shadows = true;
    view.preferredDepth = 1.088f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 8;
    for (int frame = 0; frame <= 14; ++frame)
    {
        view.eye.z() += 0.001f;
        view.preferredDepth += 0.0005f;
        const auto& patches = lod.select(view);
        if (frame < 7)
            continue;
        auto it = std::find_if(patches.begin(), patches.end(), [](const TerrainPatch& p)
        {
            return p.level == 8 && p.x == 502 && p.y == 118;
        });
        REQUIRE(it != patches.end());
        CHECK((it->morph & 7) == 14 - frame);
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Base patches stay available while neighboring survey splits settle")
{
    view.eye = {1.01f, 0.1f, 0.0f};
    view.detail.level = 2;
    view.detail.maxLevel = 8;
    view.preferredDepth = 6.0f;
    view.pixelSize = 0.0001f;
    view.minLevel = 6;
    for (int frame = 0; frame < 24; ++frame)
    {
        view.eye.z() -= 0.0001f;
        const auto& patches = lod.select(view);
        view.minLevel = 4;
        CHECK(std::any_of(patches.begin(), patches.end(), [](const TerrainPatch& p)
        {
            return p.level == 6 && p.x == 124 && p.y == 24;
        }));
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Balancing respects the budget reserved for pending refinements")
{
    view.eye = {0.25f, 0.1f, 1.01f};
    view.preferredDepth = 8.0f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 6;
    lod.select(view);

    // Two successive refinement waves compete with balancing splits.
    // A newly split patch must not revert to its parent on the next frame.
    view.detail.maxLevel = 8;
    auto previous = lod.select(view);
    for (int frame = 1; frame <= 14; ++frame)
    {
        const auto& patches = lod.select(view);
        REQUIRE(std::none_of(previous.begin(), previous.end(), [&](const auto& child)
        {
            return (child.morph & 7) == 7 && std::any_of(patches.begin(), patches.end(), [&](const auto& p)
            {
                return p.level + 1 == child.level && p.x == child.x / 2 && p.y == child.y / 2;
            });
        }));
        previous = patches;
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "Pending shadow splits do not lend their budget to temporary refinements")
{
    view.shadows = true;
    view.preferredDepth = 8.0f;
    view.pixelSize = 0.0001f;
    view.detail.maxLevel = 4;
    lod.select(view);

    view.pixelSize = 0.000001f;
    view.detail.maxLevel = 8;
    auto previous = lod.select(view);
    REQUIRE(std::any_of(previous.begin(), previous.end(), [](const auto& p) { return (p.morph & 7) == 7; }));
    // Hold the camera still while successive batches of children settle.
    for (int frame = 0; frame < 20; ++frame)
    {
        const auto& patches = lod.select(view);
        REQUIRE(std::all_of(previous.begin(), previous.end(), [&](const auto& p)
        {
            if ((p.morph & 7) < 2)
                return true;
            return std::any_of(patches.begin(), patches.end(), [&](const auto& q)
            {
                return p.level == q.level && p.x == q.x && p.y == q.y && (q.morph & 7) == (p.morph & 7) - 1;
            });
        }));
        previous = patches;
    }
}

TEST_CASE_FIXTURE(SurveyFixture, "A morphing page does not roll back a settled survey layer")
{
    view.eye.setZero();
    view.pixelSize = 0.00032f;
    view.detail.maxLevel = 5;
    view.detail.pages.fill({128, 128});
    view.detail.pages[0] = view.detail.total;
    auto finePatches = [&]()
    {
        const auto& patches = lod.select(view);
        return std::count_if(patches.begin(), patches.end(), [](const auto& p)
        {
            return p.level == 5 && p.x < 16 && p.y < 16 && (p.morph & 7) == 0;
        });
    };
    auto settled = finePatches();
    REQUIRE(settled > 0);
    view.detail.pages[1] = view.detail.total;
    CHECK(finePatches() == settled);
}

TEST_CASE_FIXTURE(SurveyFixture, "A settled patch waits for its younger neighbor's edge")
{
    view.eye.setZero();
    view.pixelSize = 0.00032f;
    view.detail.maxLevel = 4;
    view.detail.pages.fill({128, 128});
    lod.select(view);
    view.detail.pages[0] = view.detail.total;
    const auto& mixed = lod.select(view);
    auto edge = std::find_if(mixed.begin(), mixed.end(), [](const TerrainPatch& p)
    {
        return p.level == 4 && (p.morph & 7) == 0 && p.morph != 0;
    });
    REQUIRE(edge != mixed.end());
    const auto patch = *edge;
    view.detail.maxLevel = 5;
    const auto& next = lod.select(view);
    CHECK(std::any_of(next.begin(), next.end(), [&](const TerrainPatch& p)
    {
        return p.level == patch.level && p.x == patch.x && p.y == patch.y && p.morph != 0;
    }));
}

TEST_CASE_FIXTURE(SurveyFixture, "Finishing the survey transition preserves nearby refinement")
{
    SUBCASE("Spare capacity fully released") { view.preferredDepth = 1.2499f; }
    SUBCASE("Layer ordering fully released") { view.preferredDepth = 1.4999f; }
    const auto before = lod.select(view);
    view.preferredDepth += 0.0002f;
    const auto& after = lod.select(view);
    auto retained = std::count_if(before.begin(), before.end(), [&](const TerrainPatch& p)
    {
        return std::any_of(after.begin(), after.end(), [&](const TerrainPatch& q)
        {
            return p.x == q.x && p.y == q.y && p.level == q.level;
        });
    });
    CHECK(retained > 0.95 * before.size());
}

TEST_CASE_FIXTURE(SurveyFixture, "A partial survey competes with ordinary terrain by projected error")
{
    // The survey covers only the first longitude root.
    view.detail.level = 2;
    view.detail.maxLevel = 8;
    view.eye = {0, 0, -0.989f};
    auto prepareBaseSplit = [&]()
    {
        view.eye.setZero();
        view.preferredDepth = 4.0f;
        view.pixelSize = 0.002f;
        lod.select(view);
        view.pixelSize = 0.0016f;
    };
    auto baseWeight = [](unsigned int weight)
    {
        return [weight](const TerrainPatch& p)
        {
            return p.level == 3 && p.x >= 8 && (p.morph & 7) == weight;
        };
    };
    SUBCASE("Base terrain outside the window retires gradually")
    {
        view.eye.setZero();
        view.preferredDepth = 4.0f;
        view.pixelSize = 0.1f;
        view.minLevel = 3;
        lod.select(view);
        view.minLevel = 2;
        SUBCASE("The survey grid stays fixed") {}
        SUBCASE("The base mesh is coarser than the survey grid")
        {
            view.detail.level = 4;
            view.detail.parentLevels = 2;
        }
        bool reverse = false;
        SUBCASE("The survey advances one level")
        {
            view.detail.level = 3;
            view.detail.parentLevels = 1;
            SUBCASE("It stays on the finer grid") {}
            SUBCASE("It returns to its parent during the fade") { reverse = true; }
        }
        for (unsigned int weight = 1; weight <= 7; ++weight)
        {
            if (reverse && weight == 3)
            {
                view.detail.level = 2;
                view.detail.parentLevels = 0;
            }
            const auto& patches = lod.select(view);
            CHECK(std::count_if(patches.begin(), patches.end(), baseWeight(weight)) == 64);
        }
        const auto& settled = lod.select(view);
        CHECK(std::count_if(settled.begin(), settled.end(), [](const auto& p)
        {
            return p.level == 2 && p.x >= 4;
        }) == 16);
    }
    SUBCASE("Ordinary terrain fades during gradual refinement outside the survey")
    {
        prepareBaseSplit();
        for (unsigned int weight = 7; weight > 0; --weight)
        {
            const auto& patches = lod.select(view);
            CHECK(std::any_of(patches.begin(), patches.end(), baseWeight(weight)));
        }
    }
    SUBCASE("A base split reverses as the survey returns to its parent")
    {
        view.detail.level = 3;
        view.detail.parentLevels = 1;
        prepareBaseSplit();
        lod.select(view);
        lod.select(view);
        view.detail.level = 2;
        view.detail.parentLevels = 0;
        view.pixelSize = 0.002f;
        const auto& patches = lod.select(view);
        CHECK(std::any_of(patches.begin(), patches.end(), baseWeight(7)));
    }
    SUBCASE("Ordinary terrain does not wait for the survey morph after a zoom cut")
    {
        view.eye.setZero();
        SUBCASE("From a settled mesh") { view.pixelSize = 0.004f; }
        SUBCASE("During a base fade") { prepareBaseSplit(); }
        lod.select(view);
        view.pixelSize = 0.0001f;
        const auto& patches = lod.select(view);
        CHECK(std::none_of(patches.begin(), patches.end(), [](const TerrainPatch& p)
        {
            return p.x >= (1 << p.level) && (p.morph & 7) != 0;
        }));
    }
    SUBCASE("A zoom cut releases intermediate base grids")
    {
        view.eye.setZero();
        view.preferredDepth = 4.0f;
        view.pixelSize = 0.0001f;
        view.minLevel = 4;
        lod.select(view);
        view.pixelSize = 0.1f;
        view.minLevel = 2;
        const auto& patches = lod.select(view);
        CHECK(std::none_of(patches.begin(), patches.end(), [](const auto& p)
        {
            return p.level > 2 && p.x >= (1 << p.level);
        }));
    }
    SUBCASE("High-error survey relief takes priority over distant curvature")
    {
        view.high = 0.01f;
        const auto& patches = lod.select(view);
        REQUIRE(patches.size() <= TerrainLOD::MaxLeaves);
        CHECK(std::none_of(patches.begin(), patches.end(), [](const TerrainPatch& patch)
        {
            return patch.x < (1 << patch.level) && patch.level < 4;
        }));
    }
    SUBCASE("Nearby curvature outside the survey still refines independently")
    {
        view.eye.z() = 0.989f;
        view.pixelSize = 0.00002f;
        const auto& patches = lod.select(view);
        CHECK(patches.size() <= TerrainLOD::MaxLeaves);
        CHECK(std::any_of(patches.begin(), patches.end(), [](const TerrainPatch& patch)
        {
            return patch.level > 5 && patch.x >= (1 << patch.level);
        }));
        CHECK(std::any_of(patches.begin(), patches.end(), [](const TerrainPatch& patch)
        {
            return patch.level >= 4 && patch.x < (1 << patch.level);
        }));
    }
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

TEST_CASE("Shadow texel density does not drive camera terrain refinement")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = 4.0f;
    frustum.transform(transform);
    TerrainView view{bounds, frustum, {0, 0, 4}, 0.001f, -0.01f, 0.01f, 0};
    SUBCASE("A caster split would force a coarser visible neighbor to split")
    {
        view.pixelSize = 0.0004f;
    }

    SUBCASE("Offscreen terrain leaves room for camera merge transitions")
    {
        view.pixelSize = 0.01f;
        view.minLevel = 3;
        view.shadows = true;
        view.shadowClip = &transform;
        view.shadowPixelSize = 1.0e-7f;
        TerrainLOD lod, control;
        lod.select(view);
        auto cameraView = view;
        cameraView.shadowClip = nullptr;
        control.select(cameraView);
        view.minLevel = 2;
        cameraView.minLevel = 2;
        const auto& patches = lod.select(view);
        const auto& expected = control.select(cameraView);
        CAPTURE(patches.size());
        CHECK(patches.size() <= TerrainLOD::MaxLeaves);
        auto merging = [](const TerrainPatch& p) { return p.level == 3 && (p.morph & 7) == 1; };
        auto count = std::count_if(expected.begin(), expected.end(), merging);
        REQUIRE(count > 0);
        CHECK(std::count_if(patches.begin(), patches.end(), merging) == count);
        return;
    }
    SUBCASE("Coarse camera grid") {}
    TerrainLOD camera, shadow;
    const auto& visible = camera.select(view);
    REQUIRE_FALSE(visible.empty());
    Eigen::Matrix4f clip = Eigen::Matrix4f::Identity();
    clip(2, 3) = 4.0f;
    view.shadows = true;
    view.shadowClip = &clip;
    view.shadowPixelSize = 0.000154f;
    const auto& patches = shadow.select(view);
    for (const auto& patch : visible)
        CHECK(std::any_of(patches.begin(), patches.end(), [&](const TerrainPatch& other)
        {
            return other.x == patch.x && other.y == patch.y && other.level == patch.level;
        }));
}

TEST_CASE("Spare terrain pages cannot change camera relief when the caster atlas shifts")
{
    TerrainWindow atlas{5, 0, 10, 8};
    atlas.cameraX = 0;
    atlas.cameraY = 10;
    atlas.cameraPages = 1u << 8;
    atlas.pages[0] = {120, 132};
    atlas.total = atlas.pages[0];
    atlas.pendingPages.set(2);
    const auto camera = atlas.cameraWindow();
    CHECK(camera.total.low == 120);
    CHECK(camera.total.high == 132);
    CHECK(camera.pendingPages[2]);
    TerrainWindow shifted{5, 63, 9, 8};
    shifted.cameraX = atlas.cameraX;
    shifted.cameraY = atlas.cameraY;
    shifted.cameraPages = atlas.cameraPages;
    shifted.reusePages(atlas);
    shifted.total = shifted.pages[0] = {0, 255};
    shifted.regionalPages.set(0);
    shifted.regionalPages.set(5);
    CHECK(shifted.containsCasterPage(4, 31, 4));
    CHECK(shifted.containsCasterPage(6, 126, 18));
    CHECK_FALSE(shifted.containsCasterPage(5, 0, 10));
    CHECK_FALSE(shifted.containsCasterPage(6, 1, 20));
    const auto other = shifted.cameraWindow();
    CHECK(other.address() == camera.address());
    CHECK(other.total.low == camera.total.low);
    CHECK(other.total.high == camera.total.high);
    CHECK(other.pendingPages == camera.pendingPages);
    CHECK(other.regionalPages.to_ulong() == 1);
    CHECK_FALSE(other.pages[3].valid());
}

TEST_CASE("A narrow offscreen survey refines the shadow grid but not its camera parent")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(0.06f, 1.0f, 0.001f, 10.0f);
    Eigen::Matrix4f clip = Eigen::Matrix4f::Identity();
    clip(2, 3) = 4.0f;
    frustum.transform(clip);
    TerrainView view{bounds, frustum, {0, 0, 4}, 0.001f, -0.01f, 0.01f, 0};
    int column = 375;
    SUBCASE("Camera refinement exhausts its budget")
    {
        view.minLevel = 12;
        column = 350;
    }
    TerrainLOD lod;
    const auto camera = lod.select(view);
    REQUIRE_FALSE(camera.empty());
    view.shadows = true;
    view.shadowClip = &clip;
    view.shadowPixelSize = 0.003f;
    view.detail = {8, column, 130, 10};
    view.detail.casterOnly = true;
    view.detail.total = view.detail.pages[0] = {0, 255};
    SUBCASE("The survey is the only detail window") {}
    SUBCASE("The same coarse leaf also contains a flat camera survey")
    {
        view.detail.casterOnly = false;
        view.detail.cameraX = 376;
        view.detail.cameraY = 130;
        view.detail.cameraPages = 1u << 8;
        view.detail.pages[1] = {128, 128};
    }
    const auto& patches = lod.select(view);
    CHECK(patches.size() == camera.size());
    const auto& casters = lod.casters();
    CHECK(std::any_of(casters.begin(), casters.end(), [&](const TerrainPatch& p)
    {
        return p.level >= 8 && view.detail.pageIndex(p.level, p.x, p.y) == 0;
    }));
}

TEST_CASE("Terrain selection rejects a planet behind the camera")
{
    TerrainBounds bounds(flatMap());
    celestia::math::Frustum frustum(0.7f, 1.5f, 0.001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(2, 3) = -4.0f;
    frustum.transform(transform);
    TerrainLOD lod;
    TerrainView view{bounds, frustum, {0, 0, -4}, 0.001f, -0.01f, 0.01f, 0};
    CHECK(lod.select(view).empty());

    // The light volume is eye-relative, unlike the camera frustum.
    Eigen::Matrix4f clip = Eigen::Matrix4f::Identity();
    clip(2, 3) = -4.0f;
    view.shadows = true;
    view.shadowClip = &clip;
    view.shadowPixelSize = 0.001f;
    CHECK(lod.select(view).empty());
    const auto& casters = lod.casters();
    REQUIRE_FALSE(casters.empty());
    CHECK(std::all_of(casters.begin(), casters.end(), [](const TerrainPatch& patch) { return patch.casts; }));
    clip(2, 3) = 10.0f;
    CHECK(lod.select(view).empty());
    CHECK(lod.casters().empty());
}

TEST_CASE("Overlapping surveys count each compact window cell once")
{
    TileCoverage area;
    TileCoverage coarse;
    coarse.add(0, 0, 8, false);
    area.add(0, 0, 16, false);
    area.add(1, 0, 16, false);
    area.add(0, 1, 16, false);
    area.add(0, 0, 16, false);
    CHECK_FALSE(area.covers(coarse, 2, 16));
    area.add(1, 1, 16, false);
    CHECK(area.covers(coarse, 2, 16));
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
