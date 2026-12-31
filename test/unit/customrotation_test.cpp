#include <array>
#include <cmath>

#include <doctest.h>

#include <celastro/date.h>
#include <celephem/customrotation.h>
#include <celephem/rotation.h>
#include <celmath/geomutil.h>
#include <celmath/mathlib.h>

namespace astro = celestia::astro;
namespace ephem = celestia::ephem;
namespace math = celestia::math;

TEST_CASE("Earth rotation follows mean sidereal time rather than the orbital clock")
{
    auto earth = ephem::GetCustomRotationModel("earth-p03lp");
    REQUIRE(earth != nullptr);

    // ERFA gmst06 at the given TT dates, with UT1 = TT - Delta T.
    // The eclipse epochs are greatest eclipse on -0479 Oct 02 and 2017 Aug 21.
    // Allow for uncertainty in historical Delta T and annual interpolation.
    struct Reference
    {
        double tt;
        double gmst;
        double tolerance;
    };
    constexpr std::array references
    {
        Reference{ 1546378.187511574, 182.971128, 0.5 }, // 16741 s (NASA eclipse catalog)
        Reference{ 2441317.5,          99.575808, 0.001 }, // 42.227 s
        Reference{ 2451545.0,         280.193942, 0.001 }, // 63.8285 s
        Reference{ 2457987.268518519, 246.644667, 0.001 }, // 68.84 s
        Reference{ 2461041.5,         100.372096, 0.001 }, // 69.1099 s
        Reference{ 2461314.5,           9.453425, 0.001 }, // 69.2065 s
    };
    for (const auto& ref : references)
    {
        CAPTURE(ref.tt);
        const double tdb = astro::TTtoTDB(ref.tt);
        const auto expected = math::YRotation(math::degToRad(180.0 - ref.gmst));
        CHECK(math::radToDeg(earth->spin(tdb).angularDistance(expected)) < ref.tolerance);
    }
}

TEST_CASE("Earth rotation stays continuous at changes in the Delta T model")
{
    auto earth = ephem::GetCustomRotationModel("earth-p03lp");
    REQUIRE(earth != nullptr);
    for (int year : { -1999, -500, 500, 1600, 1700, 1800, 1860, 1900, 1920, 1941,
                      1961, 1972, 2026, 2033, 2050, 2150, 3000 })
    {
        CAPTURE(year);
        const double tt = astro::J2000 + (year - 2000) * 365.2425;
        const auto before = earth->spin(astro::TTtoTDB(tt - astro::secsToDays(0.5)));
        const auto after = earth->spin(astro::TTtoTDB(tt + astro::secsToDays(0.5)));
        const double arcsec = math::radToDeg(before.angularDistance(after)) * 3600.0;
        CHECK(arcsec == doctest::Approx(15.041).epsilon(0.0002));
    }
}

TEST_CASE("Earth spin remains continuous across wraps and near the simulation limits")
{
    auto earth = ephem::GetCustomRotationModel("earth-p03lp");
    REQUIRE(earth != nullptr);
    CHECK(astro::estimateDeltaT(-2.0e9) == astro::estimateDeltaT(-1999.0));
    CHECK(astro::estimateDeltaT(2.0e9) == astro::estimateDeltaT(3000.0));

    // Angular velocity uses signed quaternion differences. An orientation-only
    // comparison would miss a change from q to -q at a one-turn wrap.
    const auto quarterDay = math::YRotation(math::degToRad(-90.2464));
    for (double start : { -7.3e11, astro::J2000, 7.3e11 })
    {
        CAPTURE(start);
        auto previous = earth->spin(start);
        for (int i = 1; i <= 8; ++i)
        {
            const auto current = earth->spin(start + i * 0.25);
            CHECK(current.dot(quarterDay * previous) > 0.999999);
            previous = current;
        }
    }
}

TEST_CASE("Earth-fixed eclipse locations agree with the NASA eclipse catalog")
{
    auto earth = ephem::GetCustomRotationModel("earth-p03lp");
    REQUIRE(earth != nullptr);

    // JPL Horizons (DE441), Earth-centered ecliptic J2000, light-time corrected,
    // km. Hold the ephemeris fixed to test Earth orientation independently.
    auto checkShadow = [&](double tt, const Eigen::Vector3d& sun, const Eigen::Vector3d& moon,
                           double latitude, double longitude)
    {
        CAPTURE(tt);
        const auto orientation = earth->orientationAtTime(astro::TTtoTDB(tt));
        const double lat = math::degToRad(latitude);
        const double lon = math::degToRad(longitude);
        const Eigen::Vector3d site(-std::cos(lat) * std::cos(lon), std::sin(lat),
                                    std::cos(lat) * std::sin(lon));
        const Eigen::Vector3d position = orientation.conjugate() * (6371.0 * site);
        const Eigen::Vector3d ecliptic(position.x(), -position.z(), position.y());
        const Eigen::Vector3d axis = (moon - sun).normalized();
        // Greatest-eclipse coordinates are rounded to whole degrees. A sphere
        // suffices at this precision; the site must also be on the sunlit side.
        CHECK(ecliptic.dot(sun) > 0.0);
        CHECK((ecliptic - moon).cross(axis).norm() < 100.0);
    };

    checkShadow(1546378.187511574, { -116534936.39, -91440730.79, -513994.30 },
                { -316459.14, -247843.15, 1731.03 }, 27.0, 10.0);
    checkShadow(2457987.268518519, { -129218884.26, 78749111.15, -2667.50 },
                { -317594.35, 193871.51, 2758.39 }, 37.0, -88.0);
}
