// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cmath>

#include <doctest.h>

#include <celmath/geomutil.h>
#include <celrender/ringslice.h>
#include <celrender/ringfilter.h>

namespace rc = celestia::render::detail;

TEST_CASE("Ring shadow filtering combines finite light size and screen minification")
{
    using celestia::render::ringShadowTextureFootprint;
    using celestia::render::ringShadowTextureLod;
    CHECK(ringShadowTextureFootprint(100, 1000, 100, 0.01f) == doctest::Approx(0.01f));
    CHECK(ringShadowTextureFootprint(100, 100, 100, 0.001f) == doctest::Approx(0.01f));
    CHECK(ringShadowTextureLod(1024, 0) == 0);
    CHECK(ringShadowTextureLod(1024, 1.0f / 128) == doctest::Approx(3));
    CHECK(ringShadowTextureLod(1024, ringShadowTextureFootprint(0, 0, 100, 0.01f)) == 9);
    CHECK(ringShadowTextureLod(1, 1) == 0);
    CHECK(ringShadowTextureLod(2, 1) == 1);
}

TEST_CASE("A face-on ring at a shared clip plane belongs to exactly one slice")
{
    constexpr float split = 50000.49609375f;
    const auto nearP = celestia::math::Perspective(90.f, 1.f, 0.0001f, split);
    const auto farP = celestia::math::Perspective(90.f, 1.f, split, 200000.f);
    Eigen::Matrix4f mv;
    mv << 1, 0, 0, 0,
          0, 0, 1, 0,
          0,-1, 0, 0,
          0, 0, 0, 1;
    for (float depth : {std::nextafter(split, 0.f), split, std::nextafter(split, 200000.f)})
    {
        mv(2, 3) = -depth;
        auto nearMap = rc::ringFromNdc(nearP, mv);
        auto farMap = rc::ringFromNdc(farP, mv);
        REQUIRE(nearMap.has_value());
        REQUIRE(farMap.has_value());
        CHECK(rc::makeRingSlice(*nearMap, mv, nearP, 0.0001, split, true, 30).count == (depth < split ? 4 : 0));
        CHECK(rc::makeRingSlice(*farMap, mv, farP, split, 200000, false, 30).count == (depth < split ? 0 : 4));
    }
}

TEST_CASE("An inclined ring keeps the same material coordinates across depth projections")
{
    Eigen::Matrix4f mv = Eigen::Matrix4f::Identity();
    mv.block<3, 3>(0, 0) = Eigen::AngleAxisf(0.17f, Eigen::Vector3f::UnitX()).toRotationMatrix();
    mv(2, 3) = -10000.f;
    for (float n : {0.0001f, 9000.f})
    {
        const auto p = celestia::math::Perspective(70.f, 1.6f, n, 30000.f);
        const auto h = rc::ringFromNdc(p, mv);
        REQUIRE(h.has_value());
        Eigen::Vector4d clip = p.cast<double>() * mv.cast<double>() * Eigen::Vector4d(321, 0, 1532, 1);
        Eigen::Vector3d ray = *h * Eigen::Vector3d(clip.x() / clip.w(), clip.y() / clip.w(), 1);
        CHECK(ray.x() / ray.z() == doctest::Approx(321));
        CHECK(ray.y() / ray.z() == doctest::Approx(1532));
        CHECK(1.0 / ray.z() == doctest::Approx(clip.w()));
    }
}

TEST_CASE("A grazing ring fringe belongs to the slice containing its physical extremum")
{
    Eigen::Matrix4f mv = Eigen::Matrix4f::Identity();
    mv(1, 2) = 0.1f;
    mv(2, 3) = -100.f;
    auto slice = [&](float n, float f, bool excludeFar)
    {
        const auto p = celestia::math::Perspective(90.f, 1.f, n, f);
        auto h = rc::ringFromNdc(p, mv);
        REQUIRE(h.has_value());
        return rc::makeRingSlice(*h, mv, p, n, f, excludeFar, 30, rc::RingSlicePart::FarFringe);
    };
    CHECK(slice(1.f, 130.f, true).count == 0);
    const auto nearFarPlane = slice(130.f, 200.f, false);
    const auto distantFarPlane = slice(130.f, 1e9f, false);
    REQUIRE(nearFarPlane.count >= 3);
    REQUIRE(nearFarPlane.count == distantFarPlane.count);
    for (std::size_t i = 0; i < nearFarPlane.count; ++i)
    {
        CHECK(nearFarPlane.vertices[i][0] == distantFarPlane.vertices[i][0]);
        CHECK(nearFarPlane.vertices[i][1] == distantFarPlane.vertices[i][1]);
        CHECK(nearFarPlane.vertices[i][2] == doctest::Approx(-1.f));
    }
}
