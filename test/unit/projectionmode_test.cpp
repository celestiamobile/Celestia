// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <doctest.h>

#include <celengine/fisheyeprojectionmode.h>
#include <celengine/perspectiveprojectionmode.h>

namespace
{

void checkRayIntersection(const celestia::engine::ProjectionMode& projection, float zoom)
{
    for (const auto& point : { Eigen::Vector2f(0.0f, 0.0f),
                               Eigen::Vector2f(0.3f, -0.2f),
                               Eigen::Vector2f(-0.2f, 0.4f) })
    {
        auto ray = projection.getPickRay(point.x(), point.y(), zoom);
        auto intersection = projection.getRayIntersection(ray, zoom);
        CHECK(intersection.x() == doctest::Approx(2.0f * point.x()).epsilon(1.0e-5));
        CHECK(intersection.y() == doctest::Approx(2.0f * point.y()).epsilon(1.0e-5));
    }
}

}

TEST_CASE("Perspective XR ray intersections map back to screen coordinates")
{
    celestia::engine::PerspectiveProjectionMode projection(1600.0f, 900.0f, 400, 96);
    checkRayIntersection(projection, 1.0f);
    checkRayIntersection(projection, 2.0f);
}

TEST_CASE("Fisheye XR ray intersections map back to screen coordinates")
{
    celestia::engine::FisheyeProjectionMode projection(1600.0f, 900.0f, 96);
    checkRayIntersection(projection, 1.0f);
}
