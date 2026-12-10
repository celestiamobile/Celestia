// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include <celengine/atmosphere.h>
#include <celengine/eclipse.h>
#include <celengine/shadermanager.h>
#include <celutil/associativearray.h>
#include <cmath>
#include <doctest.h>
#include <limits>
#include <numbers>

namespace
{
Atmosphere
earth()
{
    Atmosphere atmosphere;
    atmosphere.refractivity          = .000277f;
    atmosphere.refractionScaleHeight = 8.f;
    atmosphere.rayleighCoeff         = Eigen::Vector3f(.004847f, .01149f, .02870f);
    atmosphere.rayleighScaleHeight   = 8.5f;
    atmosphere.mieCoeff              = .01f;
    atmosphere.mieScaleHeight        = 1.2f;
    atmosphere.absorptionCoeff       = Eigen::Vector3f(.00407f, .00254f, .00001f);
    return atmosphere;
}
} // namespace

TEST_CASE("Finite Sun visibility distinguishes umbra, penumbra and annular eclipses")
{
    using celestia::engine::DiscVisibility;
    CHECK(DiscVisibility(1, 3, 0) == 0);
    CHECK(DiscVisibility(1, 3, 2) == 0);
    CHECK(DiscVisibility(1, 3, 4) == 1);
    CHECK(DiscVisibility(1, .5, 0) == .75);
    CHECK(DiscVisibility(0, 3, 2) == 0);
    CHECK(DiscVisibility(0, 3, 4) == 1);
    CHECK(DiscVisibility(1, 0, 0) == 1);
    double expected = 1 - (2 * std::numbers::pi / 3 - std::sqrt(3.) / 2) / std::numbers::pi;
    CHECK(DiscVisibility(1, 1, 1) == doctest::Approx(expected));
    double previous = 0;
    for (unsigned int i = 0; i <= 80; ++i)
    {
        double value = DiscVisibility(1, 3, i * .05);
        CHECK(value >= previous);
        CHECK(value >= 0);
        CHECK(value <= 1);
        previous = value;
    }
}

TEST_CASE("Finite Sun visibility remains stable with a small source")
{
    using celestia::engine::DiscVisibility;
    for (double source : { 1.e-2, 1.e-4, 1.e-6 })
    {
        double value = DiscVisibility(source, 1, 1);
        CHECK(std::isfinite(value));
        CHECK(std::abs(value - .5) < source);
        CHECK(DiscVisibility(source, 1, 1 - 2 * source) == 0);
        CHECK(DiscVisibility(source, 1, 1 + 2 * source) == 1);
    }
}

TEST_CASE("Eclipse shadow counts remain independent for every light")
{
    ShaderProperties properties;
    for (unsigned int light = 0; light < MaxShaderLights; ++light)
        properties.setEclipseShadowCountForLight(light, light % 3 + 1);
    properties.setRingShadowForLight(2, true);
    properties.setCloudShadowForLight(3, true);
    for (unsigned int light = 0; light < MaxShaderLights; ++light)
        CHECK(properties.getEclipseShadowCountForLight(light) == light % 3 + 1);
    properties.setEclipseShadowCountForLight(1, 0);
    CHECK(properties.hasShadowsForLight(0));
    CHECK_FALSE(properties.hasShadowsForLight(1));
    CHECK(properties.hasRingShadowForLight(2));
    CHECK(properties.hasCloudShadowForLight(3));
}

TEST_CASE("Earth eclipse refraction illuminates and reddens the umbra")
{
    auto atmosphere = earth();
    auto profile    = celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400, .00465);
    REQUIRE(profile != nullptr);
    const auto &center = profile->transmission.front();
    CHECK(center.x() > 0);
    CHECK(center.x() < .01f);
    CHECK(center.x() > center.y() * 5);
    CHECK(center.y() > center.z());
    CHECK(profile->transmission.back().isApprox(Eigen::Vector3f::Ones(), 1.e-4f));
    for (const auto &value : profile->transmission)
    {
        REQUIRE(value.allFinite());
        REQUIRE((value.array() >= 0).all());
    }
    CHECK(celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400.01, .00465) == profile);
    atmosphere.refractivity = 0;
    CHECK(celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400, .00465) == nullptr);
}

TEST_CASE("A transparent refracting atmosphere conserves ray energy")
{
    auto atmosphere = earth();
    atmosphere.rayleighCoeff.setZero();
    atmosphere.absorptionCoeff.setZero();
    atmosphere.mieCoeff     = 0;
    constexpr double radius = 6378.1366;
    auto profile = celestia::engine::GetEclipseProfile(atmosphere, radius, 384400, .00465);
    REQUIRE(profile != nullptr);
    double       deficit = 0;
    const double step    = profile->radius / (profile->transmission.size() - 1);
    for (unsigned int i = 1; i < profile->transmission.size(); ++i)
    {
        double low  = (1 - profile->transmission[i - 1].x()) * (i - 1) * step;
        double high = (1 - profile->transmission[i].x()) * i * step;
        deficit += (low + high) * step;
    }
    const double expected = std::pow(1 + atmosphere.refractivity, 2);
    CHECK(std::abs(deficit / (radius * radius) - expected) < .002);
}

TEST_CASE("Eclipse refraction rejects invalid and unrepresentable profiles")
{
    auto atmosphere = earth();
    SUBCASE("Atmospheric ducting")
    {
        atmosphere.refractivity = .01f;
    }
    SUBCASE("Negative extinction")
    {
        atmosphere.absorptionCoeff.x() = -.01f;
    }
    SUBCASE("Unrepresentable radial texture extent")
    {
        atmosphere.refractionScaleHeight = std::numeric_limits<float>::max();
    }
    CHECK(celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400, .00465) == nullptr);
}

TEST_CASE("Eclipse refraction catalog settings are explicit and transactional")
{
    using celestia::util::AssociativeArray;
    using celestia::util::Value;
    auto             atmosphere = earth();
    AssociativeArray invalid;
    invalid.addValue("Refractivity", Value(.001));
    invalid.addValue("RefractionScaleHeight", Value(-1.));
    CHECK_FALSE(celestia::engine::ReadEclipseRefraction(invalid, atmosphere));
    CHECK(atmosphere.refractivity == doctest::Approx(.000277).scale(0));
    for (double height : { std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           1.e100 })
    {
        AssociativeArray settings;
        settings.addValue("RefractionScaleHeight", Value(height));
        CHECK_FALSE(celestia::engine::ReadEclipseRefraction(settings, atmosphere));
        CHECK(atmosphere.refractionScaleHeight == 8);
    }
    AssociativeArray disabled;
    disabled.addValue("Refractivity", Value(0.));
    REQUIRE(celestia::engine::ReadEclipseRefraction(disabled, atmosphere));
    CHECK(atmosphere.refractivity == 0);
}
