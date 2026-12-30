// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cmath>
#include <limits>

#include <doctest.h>

#include <celengine/atmosphere.h>
#include <celengine/multiscattering.h>
#include <celengine/scatteringcache.h>
#include <celutil/logger.h>

using namespace celestia::engine;

TEST_CASE("Atmospheric scattering remains unavailable until a budgeted render-thread upload")
{
    ResourceSystem system(1);
    ScatteringCache cache(system);
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 8.0f;
    atmosphere.mieCoeff.setConstant(0.01f);

    system.beginViewGroup();
    system.beginFrame();
    CHECK(cache.find(atmosphere, 6400.0f, 72.0f) == nullptr);
    system.shutdown(); // Finish CPU work without a GL context.
    CHECK(cache.drainReady(0) == 0);
    system.beginFrame();
    CHECK(cache.find(atmosphere, 6400.0f, 72.0f) == nullptr);
    system.endViewGroup();
}

TEST_CASE("Scattering rejects shells that cannot be represented at the planet radius")
{
    celestia::util::CreateLogger();
    ResourceSystem system(1);
    ScatteringCache cache(system);
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 8.0f;
    system.beginFrame();
    const float height = -std::log(0.999999f) * atmosphere.mieScaleHeight;
    CHECK_FALSE(cache.find(atmosphere, 3396.19f, height).has_value());
    CHECK_FALSE(cache.find(atmosphere, 3396.19f, std::numeric_limits<float>::infinity()).has_value());
    CHECK(cache.size() == 0);
    system.shutdown();
}

TEST_CASE("Scattering queues every visible medium across one or more views")
{
    ResourceSystem system(1);
    ScatteringCache cache(system);
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 8.0f;
    for (bool split : { true, false })
    {
        if (split)
            system.beginViewGroup();
        system.beginFrame();
        for (int i = 0; i < 9; ++i)
        {
            if (split && i == 4)
                system.beginFrame();
            CHECK(cache.find(atmosphere, 6400.0f + i, 72.0f) == nullptr);
        }
        if (split)
            system.endViewGroup();
        CHECK(cache.size() == 9);
    }
    system.beginFrame();
    CHECK(cache.find(atmosphere, 6500.0f, 72.0f) == nullptr);
    CHECK(cache.size() == 9);
    system.shutdown();
}

TEST_CASE("Scattering accepts a shared height but rejects invalid optical parameters")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 10.0f;
    CHECK(atmosphere.hasValidScatteringParameters());
    atmosphere.rayleighScaleHeight = -1.0f;
    CHECK_FALSE(atmosphere.hasValidScatteringParameters());
    atmosphere.rayleighScaleHeight = 8.0f;
    atmosphere.miePhaseAsymmetry = 1.0f;
    CHECK_FALSE(atmosphere.hasValidScatteringParameters());
    atmosphere.miePhaseAsymmetry = -0.5f;
    CHECK(atmosphere.hasValidScatteringParameters());
    atmosphere.mieCoeff.y() = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(atmosphere.hasValidScatteringParameters());
}

TEST_CASE("Planetary occultation recedes below the local horizon with altitude")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 10.0f;
    auto lut = computeSolarTransmission({ atmosphere, 6400.0f, 90.0f });
    // In vacuum a ray about five degrees below horizontal is blocked at the
    // surface but clears the planet at the top of this shell.
    constexpr int x = static_cast<int>(0.35 * (TransmissionSize - 1)); // mu = -0.3^2
    CHECK(lut[x][0] == 0.0f);
    CHECK(lut[(TransmissionSize - 1) * TransmissionSize + x][0] == 1.0f);
}

TEST_CASE("Solar transmission uses full extinction even for forward scattering")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 10.0f;
    atmosphere.mieCoeff.setConstant(0.1f);
    atmosphere.miePhaseAsymmetry = 1.0f;
    ScatteringMedium medium(atmosphere, 6400.0f, 90.0f);
    auto lut = computeSolarTransmission(medium);
    CHECK(lut[TransmissionSize - 1][0] == doctest::Approx(std::exp(std::exp(-9.0) - 1.0)));
    CHECK(lut.back()[0] == doctest::Approx(1.0));

    atmosphere.mieCoeff.setZero();
    CHECK_FALSE(medium == ScatteringMedium(atmosphere, 6400.0f, 90.0f));
}

TEST_CASE("The beam distance bound keeps grazing sunlight and distant receivers")
{
    const Eigen::Vector3d sun(100000, 0, 0);
    CHECK(minimumBeamDistance({ 50000, 140, 0 }, 100, sun, 100) == 0.0);
    CHECK(minimumBeamDistance({ 0, 99, 0 }, 100, sun, 0) == 0.0);

    // The observer misses the shell, but a receiver 2,000 km to the side
    // sees the planet centered on the Sun.
    const double minimum = minimumBeamDistance({ 50000, 1000, 0 }, 100, sun, 100);
    CHECK(minimum > 1000.0);
    CHECK(minimum < 2000.0);
}

TEST_CASE("Direct sunlight reddens near the horizon without counting the eclipse twice")
{
    Atmosphere atmosphere;
    atmosphere.rayleighScaleHeight = 8.5f;
    atmosphere.rayleighCoeff = { 0.004847f, 0.01149f, 0.02870f };
    atmosphere.mieScaleHeight = 1.2f;
    atmosphere.mieCoeff.setConstant(0.01f);
    ScatteringMedium medium(atmosphere, 6378.0f, 76.0f);
    auto sunset = solarBeamTransmission(medium, 0.15f, 0.012f, 0.00465, true);
    auto noon = solarBeamTransmission(medium, 0.15f, 1.0f, 0.00465, true);
    CHECK(sunset.x() > sunset.y());
    CHECK(sunset.y() > sunset.z());
    CHECK((sunset < noon).all());
    CHECK((solarBeamTransmission(medium, 10.0, 1.0, 0.22, true) < 1.0f).all());
    const auto point = solarBeamTransmission(medium, 0.0, 0.0, 0.0, true);
    CHECK(solarBeamTransmission(medium, 0.0, 0.0, 0.00465, true).x() > point.x());
    CHECK((solarBeamTransmission(medium, 80.0f, 1.0f, 0.00465, true) == 1.0f).all());
    CHECK((solarBeamTransmission(medium, 0.15, -0.1, 0.00465, false) == 1.0f).all());
    const double horizon = std::acos(6378.0 / 10378.0);
    const double occulted = -std::sin(horizon + 1.1 * std::asin(0.00465));
    CHECK((solarBeamTransmission(medium, 4000.0, occulted, 0.00465, false) == 1.0f).all());
    CHECK((solarBeamTransmission(medium, 0.15, 0.012, 0.00465, false) - sunset).abs().maxCoeff() < 1e-5f);
    CHECK((solarBeamTransmission(medium, 3.0e7, -1.0, 0.00465, true) == 1.0f).all());
    atmosphere.rayleighCoeff.setZero();
    atmosphere.mieCoeff.setZero();
    CHECK((solarBeamTransmission({ atmosphere, 6378.0f, 76.0f }, 0.0f, 0.0f, 0.00465, true) == 1.0f).all());
}

TEST_CASE("Direct sunlight preserves the independent Mie height and vertical haze column")
{
    Atmosphere atmosphere;
    atmosphere.rayleighScaleHeight = 8.5f;
    atmosphere.mieScaleHeight = 1.2f;
    atmosphere.mieCoeff.setConstant(0.01f);
    atmosphere.mieAbsorption.setConstant(0.02f);
    ScatteringMedium medium(atmosphere.modelExtinction(), 6378.0f, 76.0f);
    const auto overhead = solarBeamTransmission(medium, 0.0, 1.0, 0.00465, true);
    CHECK(overhead.x() == doctest::Approx(std::exp(-0.036f)).epsilon(1e-5f));
    CHECK(medium.gasHeight == 8.5f);
    CHECK(medium.mieHeight == 1.2f);
    CHECK(atmosphere.hasDistinctScaleHeights());
    atmosphere.rayleighScaleHeight = atmosphere.mieScaleHeight;
    CHECK_FALSE(atmosphere.hasDistinctScaleHeights());
    atmosphere.rayleighScaleHeight = 0.0f;
    CHECK_FALSE(atmosphere.hasDistinctScaleHeights());
    CHECK(ScatteringMedium(atmosphere, 6378.0f, 76.0f).gasHeight == 1.2f);
}

TEST_CASE("A Rayleigh-only model sunset does not need a Mie scale height")
{
    Atmosphere atmosphere;
    atmosphere.rayleighScaleHeight = 8.5f;
    atmosphere.rayleighCoeff = { 0.004847f, 0.01149f, 0.02870f };
    const auto extinction = atmosphere.modelExtinction();
    REQUIRE(extinction.hasValidScatteringParameters());
    const auto sunset = solarBeamTransmission({ extinction, 6378.0f, 76.0f }, 0.15, 0.012, 0.00465, true);
    CHECK(sunset.x() > sunset.y());
    CHECK(sunset.y() > sunset.z());
    atmosphere.mieAbsorption.setConstant(0.01f);
    CHECK_FALSE(atmosphere.modelExtinction().hasValidScatteringParameters());
}

TEST_CASE("A grazing solar ray stays attenuated as a model leaves the atmosphere")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 1.2f;
    atmosphere.rayleighScaleHeight = 8.5f;
    atmosphere.rayleighCoeff = { 0.004847f, 0.01149f, 0.02870f };
    ScatteringMedium medium(atmosphere, 6378.0f, 76.0f);
    auto grazing = [&](double height)
    {
        const double sine = (medium.radius + 3.0) / (medium.radius + height);
        return solarBeamTransmission(medium, height, -std::sqrt(1.0 - sine * sine), 0.0, true);
    };
    const auto below = grazing(75.99);
    const auto above = grazing(76.01);
    CHECK(above.x() < 0.2f);
    CHECK(above.x() > above.y());
    CHECK((below - above).abs().maxCoeff() < 0.001f);
    CHECK((grazing(125.0) - above).abs().maxCoeff() < 0.001f);
    CHECK((solarBeamTransmission(medium, 125.0, -0.01, 0.00465, true) == 1.0f).all());
    CHECK(solarBeamTransmission(medium, 77.0, 0.0, 0.16, true).x() < 1.0f);
    const double distance = std::hypot(6378.0, 8000.0);
    const auto disk = solarBeamTransmission(medium, distance - 6378.0, -8000.0 / distance, 0.00465, true);
    CHECK(disk.x() > 0.3f);
    CHECK(disk.x() < 1.0f);
    const double clear = std::hypot(6418.0, 8000.0);
    auto unobstructed = [&](bool eclipses)
    {
        return solarBeamTransmission(medium, clear - 6378.0, -8000.0 / clear, 0.00465, eclipses);
    };
    CHECK((unobstructed(true) == unobstructed(false)).all());
    CHECK(solarBeamTransmission(medium, 50.0, -0.12, 0.11, true).x() < 1.0f);
}

TEST_CASE("Solar transmission integrates gas and haze absorption at independent heights")
{
    Atmosphere atmosphere;
    atmosphere.rayleighScaleHeight = 8.0f;
    atmosphere.mieScaleHeight = 2.0f;
    atmosphere.absorptionCoeff = { 0.125f, 0.0f, 0.125f };
    atmosphere.mieAbsorption = { 0.0f, 0.5f, 0.5f };
    auto lut = computeSolarTransmission({ atmosphere, 6400.0f, 32.0f });

    // Equal vertical optical depths to infinity, but only the column
    // above the observer and below the finite shell contributes here.
    for (int y : { 0, TransmissionSize / 2, TransmissionSize - 1 })
    {
        double v = static_cast<double>(y) / (TransmissionSize - 1);
        double altitude = 32.0 * v * v;
        double gas = std::exp(std::exp(-4.0) - std::exp(-altitude / 8.0));
        double haze = std::exp(std::exp(-16.0) - std::exp(-altitude / 2.0));
        const auto& zenith = lut[(y + 1) * TransmissionSize - 1];
        CHECK(zenith[0] == doctest::Approx(gas).epsilon(0.0001));
        CHECK(zenith[1] == doctest::Approx(haze).epsilon(0.0001));
        CHECK(zenith[2] == doctest::Approx(gas * haze).epsilon(0.0001));
    }
}

TEST_CASE("Diffuse return agrees with a unit-optical-depth isotropic slab")
{
    // Black ground, vertical incident and outgoing rays. Independent
    // plane-parallel discrete ordinates (512 layers, 48 nodes/hemisphere)
    // gives 4*pi*L/E = 1.077434, of which 0.432316 is single scattering.
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 10.0f;
    atmosphere.mieCoeff.setConstant(0.1f);
    ScatteringMedium medium(atmosphere, 6400.0f, 90.0f);
    auto lut = computeMultipleScattering(medium, computeSolarTransmission(medium));
    double result = 0.0;
    double previousTransmission = std::exp(std::exp(-9.0) - 1.0);
    for (int i = 1; i < ScatterLutSize; ++i)
    {
        double v = static_cast<double>(i) / (ScatterLutSize - 1);
        double height = 9.0 * v * v;
        double transmission = std::exp(std::exp(-9.0) - std::exp(-height));
        auto index = i * ScatterLutSize - 1;
        result += 0.5 * (lut[index][0] + lut[index + ScatterLutSize][0]) *
                  (transmission - previousTransmission);
        previousTransmission = transmission;
    }
    // Allow for curvature and angular quadrature. The final row stores
    // cosine-weighted downwelling irradiance, excluding the direct beam.
    CHECK(std::abs(result - 0.645118) < 0.04);
    CHECK(std::abs(lut.back()[0] - 0.290776) < 0.01);
    CHECK(lut.back()[3] == 0.0f);
}

TEST_CASE("Thick conservative haze has a bounded directional component")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 50.0f;
    atmosphere.mieCoeff.setConstant(0.4f);
    atmosphere.miePhaseAsymmetry = 0.65f;
    ScatteringMedium medium(atmosphere, 2575.0f, 450.0f);
    auto lut = computeMultipleScattering(medium, computeSolarTransmission(medium));
    for (const auto& sample : lut)
    {
        REQUIRE((sample[3] >= 0.0f && sample[3] <= 1.0f));
        REQUIRE((std::isfinite(sample[0]) && sample[0] >= 0.0f));
    }
    CHECK(lut[ScatterLutSize - 1][3] < lut[ScatterLutSize * ScatterLutSize - 1][3]);
    CHECK(lut.back()[0] > 0.0f);
}

TEST_CASE("Absorption alone cannot produce diffuse atmospheric illumination")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 10.0f;
    atmosphere.mieAbsorption = { 0.0f, 0.01f, 1.0f };
    ScatteringMedium medium(atmosphere, 6400.0f, 90.0f);
    auto lut = computeMultipleScattering(medium, computeSolarTransmission(medium));
    for (const auto& sample : lut)
        for (float value : sample)
            REQUIRE(value == 0.0f);
}

TEST_CASE("Multiple scattering preserves spectral symmetry and responds to aerosol absorption")
{
    Atmosphere atmosphere;
    atmosphere.mieScaleHeight = 50.0f;
    atmosphere.rayleighScaleHeight = 36.0f;
    atmosphere.mieCoeff.setConstant(0.1f);
    atmosphere.mieAbsorption = { 0.0f, 0.0f, 0.03f };
    ScatteringMedium medium(atmosphere, 2575.0f, 450.0f);
    auto lut = computeMultipleScattering(medium, computeSolarTransmission(medium));
    for (const auto& sample : lut)
    {
        REQUIRE(sample[0] == sample[1]);
        for (float value : sample)
            REQUIRE((std::isfinite(value) && value >= 0.0f));
    }

    const auto& zenith = lut[ScatterLutSize - 1];
    CHECK(zenith[0] > zenith[2]);
    CHECK(zenith[2] > 0.0f);
    CHECK(lut.front()[0] == 0.0f);

    atmosphere.miePhaseAsymmetry = 0.7f;
    CHECK_FALSE(medium == ScatteringMedium(atmosphere, 2575.0f, 450.0f));
    atmosphere.miePhaseAsymmetry = 0.0f;
    atmosphere.mieAbsorption.x() = 0.01f;
    CHECK_FALSE(medium == ScatteringMedium(atmosphere, 2575.0f, 450.0f));
}
