// astro_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <cmath>
#include <limits>
#include <numbers>

#include <doctest.h>

#include <celastro/astro.h>
#include <celengine/body.h>
#include <celengine/radiometry.h>

namespace astro = celestia::astro;

TEST_SUITE_BEGIN("Irradiance");

TEST_CASE("Globular resolution limits blending in dense cores without suppressing loose clusters")
{
    using celestia::engine::detail::globularResolutionBudget;
    float dense = globularResolutionBudget(1466.f, 883.f);
    CHECK(dense < 128.f);
    CHECK(dense > 0.f);
    CHECK(globularResolutionBudget(1466.f, 1.f) > 8192.f);
    CHECK(globularResolutionBudget(2932.f, 883.f) == doctest::Approx(4.f * dense));
}

TEST_CASE("Globular King profile preserves integrated light across core sizes")
{
    using celestia::engine::detail::globularProfileArea;
    constexpr double tidal = 150.0;
    constexpr double step = tidal / 32768;
    for (double core : { 0.5, 2.0, 50.0 })
    {
        double edge = 1.0 / std::hypot(1.0, tidal / core);
        double area = 0.0;
        for (double r = step / 2; r < tidal; r += step)
        {
            double profile = 1.0 / std::hypot(1.0, r / core) - edge;
            area += 2 * std::numbers::pi * r * step * profile * profile;
        }
        CHECK(globularProfileArea(core, tidal) == doctest::Approx(area).epsilon(1e-6));
    }
}

TEST_CASE("Comet dust scattering follows the quadrature-normalized Halley-Marcus curve")
{
    using celestia::engine::detail::cometDustPhase;
    auto phase = [](double degrees)
    {
        return cometDustPhase(std::cos(degrees * std::numbers::pi / 180.0));
    };
    CHECK(phase(30.0) == doctest::Approx(0.7706).epsilon(0.001));
    CHECK(phase(41.999) == doctest::Approx(phase(42.001)).epsilon(0.001));
    CHECK(phase(90.0) == doctest::Approx(1.0));
    CHECK(phase(150.0) == doctest::Approx(18.2284).epsilon(0.001));
    CHECK(cometDustPhase(-1.000001) == doctest::Approx(2290.4753).epsilon(0.001));
    CHECK(cometDustPhase(1.000001) == doctest::Approx(1.8604).epsilon(0.001));
}

TEST_CASE("Nearby comet dust scatters at the local phase angle rather than the nucleus angle")
{
    using celestia::engine::detail::CometDustLight;
    using celestia::engine::detail::cometDustIrradiance;
    const CometDustLight lights[] = { { { 200e6, 0, 0 }, 1.0f } };
    double angle = 165.0 * std::numbers::pi / 180.0;
    Eigen::Vector3d direction(std::cos(angle), std::sin(angle), 0.0);
    Eigen::Vector3d dust(5e6, 0.0, 0.0);

    // The same dust sample is at 160.12 degrees up close and 164.22 degrees farther away.
    CHECK(cometDustIrradiance(lights, 20e6 * direction, dust) == doctest::Approx(30.4071).epsilon(0.0001));
    CHECK(cometDustIrradiance(lights, 100e6 * direction, dust) == doctest::Approx(56.1924).epsilon(0.0001));
}

TEST_CASE("Comet dust illumination uses each star's distance and direction at the sample")
{
    using celestia::engine::detail::CometDustLight;
    using celestia::engine::detail::cometDustIrradiance;
    double au = astro::AUtoKilometers(1.0);
    const CometDustLight lights[] = { { { au, -1e6, 0 }, 1.0f }, { { 0, 2 * au - 1e6, 0 }, 2.0f } };
    Eigen::Vector3d dust(0, 1e6, 0);
    // Quadrature at 1 AU plus backscatter at 2 AU.
    CHECK(cometDustIrradiance(lights, { 0, 20e6, 0 }, dust) == doctest::Approx(1.0 + 0.5 * 1.8604));
}

TEST_CASE("Comet mesh solid angles are independent of scale and winding")
{
    using celestia::engine::detail::cometTriangleFlux;
    Eigen::Vector3d a(1, 0, 0), b(0, 1, 0), c(0, 0, 1);
    // A facet spanning one octant covers 1/8 of the sky, even close to the observer.
    CHECK(cometTriangleFlux(a, b, c, 1, 1, 1) == doctest::Approx(std::numbers::pi / 2));
    CHECK(cometTriangleFlux(0.01 * a, 0.01 * c, 0.01 * b, 1, 1, 1) == doctest::Approx(std::numbers::pi / 2));
    CHECK(cometTriangleFlux(a, b, b, 1, 1, 1) == 0.0);
    Eigen::Vector3d start(12932.224, 7218.12, 5574.999);
    Eigen::Vector3d repeated(94325.2234, 34421.11, 12323.889);
    CHECK(cometTriangleFlux(start, repeated, repeated, 1, 0, 0) == 0.0);
    Eigen::Vector3d far = 1e8 * c;
    CHECK(cometTriangleFlux(far, far + a, far + b, 1, 1, 1) == doctest::Approx(5e-17).scale(0.0));
}

TEST_CASE("Comet apex flux accounts for perspective interpolation")
{
    using celestia::engine::detail::cometTriangleFlux;
    // First facet of a 120 x 48 tail viewed from 0.0001 tail lengths away.
    double radius = 1000.0 / 120;
    double angle = std::numbers::pi / 24;
    Eigen::Vector3d apex(0, 0, 1);
    Eigen::Vector3d b(radius, 0, 1 + 10000.0 / (120 * 120));
    Eigen::Vector3d c(radius * std::cos(angle), radius * std::sin(angle), b.z());
    // Independent 64 x 64 planar quadrature with unit brightness only at the apex.
    auto expected = doctest::Approx(0.078338074944614).scale(0.0);
    CHECK(cometTriangleFlux(apex, b, c, 1, 0, 0) == expected);
    CHECK(cometTriangleFlux(c, b, apex, 0, 0, 1) == expected);
}

TEST_CASE("Reflected body irradiance retains legacy brightness unless calibration is requested")
{
    Body body(nullptr, "Reflector");
    body.setSemiAxes(Eigen::Vector3f::Constant(1000.0f));
    body.setGeomAlbedo(0.3f);
    const Eigen::Vector3d sunPosition(10000.0, 0.0, 0.0);
    const Eigen::Vector3d fullPhaseViewer(50000.0, 0.0, 0.0);
    float legacy = body.getApparentIrradiance(1.0f, sunPosition, fullPhaseViewer, false, 0.0f);
    CHECK(legacy == doctest::Approx(astro::lumToIrradiance(0.00075f, 50000.0f)));
    CHECK(body.getApparentIrradiance(1.0f, sunPosition, fullPhaseViewer, true, 0.0f) / legacy
          == doctest::Approx(4.0f));

    const Eigen::Vector3d quarterPhaseViewer(0.0, 50000.0, 0.0);
    CHECK(body.getApparentIrradiance(1.0f, sunPosition, quarterPhaseViewer, false, 0.0f)
          == doctest::Approx(legacy * 0.5f));
    CHECK(body.getApparentIrradiance(1.0f, sunPosition, quarterPhaseViewer, true, 0.0f) / legacy
          == doctest::Approx(4.0f / std::numbers::pi_v<float>));
    CHECK(body.getApparentIrradiance(1.0f, sunPosition, quarterPhaseViewer, true, 1.0f)
          < body.getApparentIrradiance(1.0f, sunPosition, quarterPhaseViewer, true, 0.0f));
}

TEST_CASE("Distant irradiance follows inverse-square falloff without overflowing")
{
    float distance = astro::lightYearsToKilometers(1.0f);
    float reference = astro::lumToIrradiance(1.0f, distance);
    for (float scale : { 1000.0f, 10000.0f })
    {
        CAPTURE(scale);
        float actual = astro::lumToIrradiance(1.0f, distance * scale);
        CHECK(actual > 0.0f);
        CHECK(actual * scale * scale == doctest::Approx(reference));
    }
}

TEST_CASE("Finite source and distance extremes retain representable irradiance")
{
    float distance = astro::lightYearsToKilometers(1.0f);
    float reference = astro::lumToIrradiance(1.0f, distance);
    struct Sample
    {
        float luminosity;
        float distance;
    };
    const Sample samples[] = {
        { 1.0e20f, distance },
        { std::numeric_limits<float>::max(), std::numeric_limits<float>::max() },
    };
    for (const auto& sample : samples)
    {
        CAPTURE(sample.luminosity);
        CAPTURE(sample.distance);
        float actual = astro::lumToIrradiance(sample.luminosity, sample.distance);
        double distanceRatio = static_cast<double>(sample.distance) / distance;
        CHECK(std::isfinite(actual));
        CHECK(actual > 0.0f);
        CHECK(actual / static_cast<double>(sample.luminosity) * distanceRatio * distanceRatio
              == doctest::Approx(reference));
    }
}

TEST_CASE("Absolute magnitude conversion preserves representable irradiance beyond float luminosity range")
{
    struct Sample
    {
        float magnitude;
        float distance;
    };
    const Sample samples[] = {
        { -100.0f, 10000.0f },
        { 120.0f, 0.000001f },
    };
    for (const auto& sample : samples)
    {
        CAPTURE(sample.magnitude);
        CAPTURE(sample.distance);
        float expected = astro::magToIrradiance(astro::absToAppMag(sample.magnitude, sample.distance));
        float actual = astro::absMagToIrradiance(sample.magnitude, astro::lightYearsToKilometers(sample.distance));
        REQUIRE(std::isfinite(expected));
        REQUIRE(expected > 0.0f);
        REQUIRE(std::isfinite(actual));
        CHECK(actual / expected == doctest::Approx(1.0f));
    }
}

TEST_SUITE_END();
