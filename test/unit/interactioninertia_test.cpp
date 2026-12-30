// interactioninertia_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <limits>

#include <doctest.h>

#include <celestia/interactioninertia.h>

namespace
{

using celestia::InteractionInertia;

void move(InteractionInertia& inertia, double time, double radians, double screen = 0.01, bool orbit = false)
{
    inertia.update(time);
    inertia.record(Eigen::Quaterniond(Eigen::AngleAxisd(radians, Eigen::Vector3d::UnitY())),
                   Eigen::Vector2d(screen, 0.0), orbit);
}

InteractionInertia fling(double radians = 0.01, double screen = 0.01, bool orbit = false, double inputAge = 0.0)
{
    InteractionInertia inertia(0.0);
    for (int i = 1; i <= 12; ++i)
        move(inertia, i * 0.01, radians, screen, orbit);
    inertia.release(0.12, inputAge);
    return inertia;
}

Eigen::Quaterniond coast(InteractionInertia& inertia, int fps, double duration)
{
    Eigen::Quaterniond rotation = Eigen::Quaterniond::Identity();
    for (int i = 0; i < static_cast<int>(fps * duration); ++i)
        rotation = (inertia.advance(1.0 / fps).cast<double>() * rotation).normalized();
    return rotation;
}

} // namespace

TEST_SUITE_BEGIN("Interaction inertia");

TEST_CASE("Release coasting integrates the same rotation at different frame rates")
{
    for (double duration : { 0.5, 2.0 })
    {
        auto reference = fling();
        Eigen::Quaterniond expected = coast(reference, 120, duration);
        for (int fps : { 30, 60 })
        {
            auto inertia = fling();
            CHECK(coast(inertia, fps, duration).angularDistance(expected) < 1.0e-6);
            CHECK(inertia.coasting() == reference.coasting());
        }
    }
}

TEST_CASE("Only a recent moving release starts coasting")
{
    InteractionInertia inertia(0.0);
    move(inertia, 0.01, 0.01);
    move(inertia, 0.02, 0.01);
    SUBCASE("Normal release")
    {
        inertia.release(0.02);
        CHECK(inertia.coasting());
    }
    SUBCASE("Held still before release")
    {
        inertia.release(0.2);
        CHECK_FALSE(inertia.coasting());
    }
    SUBCASE("Stationary events cannot keep old motion alive")
    {
        for (int i = 3; i <= 15; ++i)
            move(inertia, i * 0.01, 0.0, 0.0);
        inertia.release(0.15);
        CHECK_FALSE(inertia.coasting());
    }
    SUBCASE("Cancellation")
    {
        inertia.cancel();
        inertia.release(0.02);
        CHECK_FALSE(inertia.coasting());
    }
    CHECK_FALSE(fling(0.0001, 0.0001).coasting());
}

TEST_CASE("A blocked orbit discards momentum but allows a new fling")
{
    InteractionInertia inertia(0.0);
    move(inertia, 0.01, 0.03, 0.03, true);
    inertia.update(0.02);
    inertia.resetSamples();
    SUBCASE("Release at the limit")
    {
        inertia.release(0.02);
        CHECK_FALSE(inertia.coasting());
    }
    SUBCASE("Catch-up rotation opposes the returning pointer")
    {
        move(inertia, 0.03, 0.7, -0.11, true);
        inertia.release(0.03);
        CHECK_FALSE(inertia.coasting());
    }
    SUBCASE("Reverse before release")
    {
        move(inertia, 0.03, 0.7, -0.11, true);
        move(inertia, 0.04, -0.01, -0.01, true);
        inertia.release(0.04);
        REQUIRE(inertia.coasting());
        CHECK(inertia.isOrbit());
        CHECK(inertia.advance(1.0 / 60.0).y() < 0.0f);
    }
}

TEST_CASE("A reversal uses recent movement rather than the whole drag")
{
    InteractionInertia inertia(0.0);
    for (int i = 1; i <= 100; ++i)
        move(inertia, i * 0.01, 0.01);
    for (int i = 101; i <= 112; ++i)
        move(inertia, i * 0.01, -0.01, -0.01);
    inertia.release(1.12);
    CHECK(inertia.coasting());
    CHECK(inertia.advance(1.0 / 60.0).y() < 0.0f);
}

TEST_CASE("Orbit and look preserve their applied rotation direction and sensitivity")
{
    auto look = fling();
    auto orbit = fling(0.01, 0.01, true);
    CHECK(look.advance(0.02).angularDistance(orbit.advance(0.02)) < 1.0e-6f);

    auto surface = fling(1.0e-7);
    REQUIRE(surface.coasting());
    CHECK(surface.advance(0.02).y() > 0.0f);

    auto fast = fling(0.1, 0.1);
    CHECK(Eigen::AngleAxisf(fast.advance(0.02)).angle() < 0.08f);
}

TEST_CASE("Interruption and repeated completion never restart or snap momentum")
{
    auto inertia = fling();
    REQUIRE(inertia.coasting());
    inertia.advance(0.02);
    inertia.cancel();
    inertia.cancel();
    inertia.release(0.12);
    CHECK_FALSE(inertia.coasting());
    CHECK(inertia.advance(0.02).isApprox(Eigen::Quaternionf::Identity()));

    auto completed = fling();
    coast(completed, 60, 2.0);
    completed.release(0.12);
    CHECK_FALSE(completed.coasting());
    CHECK(completed.advance(0.02).isApprox(Eigen::Quaternionf::Identity()));

    auto duplicateEnd = fling();
    duplicateEnd.release(0.12);
    CHECK(duplicateEnd.coasting());
}

TEST_CASE("Batched input accumulates accepted motion without using queue timing")
{
    InteractionInertia inertia(10.0);
    move(inertia, 10.01, 0.01);
    move(inertia, 10.01, 0.01);
    move(inertia, 10.02, 0.01);
    inertia.release(10.02);
    REQUIRE(inertia.coasting());

    auto reference = fling(0.015, 0.015);
    CHECK(inertia.advance(0.02).angularDistance(reference.advance(0.02)) < 1.0e-6f);
}

TEST_CASE("Mode changes, invalid timing and long stalls discard momentum")
{
    InteractionInertia inertia(0.0);
    move(inertia, 0.01, 0.01);
    SUBCASE("Look to orbit")
    {
        move(inertia, 0.02, 0.01, 0.01, true);
    }
    SUBCASE("Out of order input")
    {
        move(inertia, 0.005, 0.01);
    }
    SUBCASE("Invalid timestamp")
    {
        inertia.update(std::numeric_limits<double>::quiet_NaN());
    }
    inertia.release(0.02);
    CHECK_FALSE(inertia.coasting());

    auto stalled = fling();
    CHECK(stalled.advance(1.0).isApprox(Eigen::Quaternionf::Identity()));
    CHECK_FALSE(stalled.coasting());
}

TEST_CASE("Delayed releases age the coast without replaying missed movement")
{
    auto reference = fling();
    reference.advance(0.1);
    auto delayed = fling(0.01, 0.01, false, 0.1);
    REQUIRE(delayed.coasting());
    CHECK(coast(delayed, 120, 2.0).angularDistance(coast(reference, 120, 2.0)) < 1.0e-6);

    for (double age : { -0.01, 0.251, std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::quiet_NaN() })
    {
        auto stale = fling(0.01, 0.01, false, age);
        CHECK_FALSE(stale.coasting());
        CHECK(stale.advance(0.01).isApprox(Eigen::Quaternionf::Identity()));
    }
}

TEST_SUITE_END();
