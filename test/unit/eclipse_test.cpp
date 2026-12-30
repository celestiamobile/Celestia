// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include <algorithm>
#include <celengine/atmosphere.h>
#include <celengine/eclipse.h>
#include <celengine/lightenv.h>
#include <celengine/resourcesystem.h>
#include <celengine/shadermanager.h>
#include <celutil/associativearray.h>
#include <cmath>
#include <doctest.h>
#include <future>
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
    atmosphere.mieCoeff.setConstant(.01f);
    atmosphere.mieScaleHeight        = 1.2f;
    atmosphere.absorptionCoeff       = Eigen::Vector3f(.00407f, .00254f, .00001f);
    return atmosphere;
}

struct EclipseCacheFixture
{
    celestia::engine::ResourceSystem system{1};
    celestia::engine::EclipseProfileCache cache;
    Atmosphere atmosphere = earth();

    auto find(double distance, double angle = .00465)
    {
        return cache.find(system, atmosphere, 6400, distance, angle, 0);
    }

    void waitForWorker()
    {
        std::promise<void> finished;
        system.submit([&finished] { finished.set_value(); });
        finished.get_future().wait();
    }
};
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

TEST_CASE("Eclipse point samples interpolate past coincident contact radii")
{
    celestia::engine::EclipseProfile profile;
    profile.radius = 4.0f;
    profile.pixels.fill(Eigen::Vector4f(1, 1, 1, 4));
    profile.pixels[0] = {0, 0, 0, 0};
    profile.pixels[1] = {0, 0, 0, 2};
    profile.pixels[2] = {0.5f, 0, 0, 2};
    CHECK(profile.sample(0).isZero());
    CHECK(profile.sample(2).isApprox(Eigen::Vector3f(0.5f, 0, 0)));
    CHECK(profile.sample(3).isApprox(Eigen::Vector3f(0.75f, 0.5f, 0.5f)));
    CHECK(profile.sample(4).isOnes());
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
    const auto &center = profile->pixels.front();
    CHECK(center.x() > 0);
    CHECK(center.x() < .01f);
    CHECK(center.x() > center.y() * 5);
    CHECK(center.y() > center.z());
    CHECK(profile->pixels.back().head<3>().isApprox(Eigen::Vector3f::Ones(), 1.e-4f));
    for (const auto &value : profile->pixels)
    {
        REQUIRE(value.allFinite());
        REQUIRE((value.array() >= 0).all());
    }
    atmosphere.mieAbsorption.x() = .02f;
    auto absorbed = celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400, .00465);
    REQUIRE(absorbed != nullptr);
    CHECK(absorbed->pixels.front().x() < center.x());
    CHECK(absorbed->pixels.front().y() == center.y());
    atmosphere.refractivity = 0;
    CHECK(celestia::engine::GetEclipseProfile(atmosphere, 6378.1366, 384400, .00465) == nullptr);
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "A low orbiter sees atmospheric extinction at geometric limb crossing")
{
    constexpr double radius = 6378.1366;
    const double axial = std::sqrt(400 * (2 * radius + 400));
    auto atLimb = [&] { return cache.find(system, atmosphere, radius, axial, .00465, radius); };
    system.beginFrame();
    CHECK_FALSE(atLimb());
    waitForWorker();
    system.beginFrame();
    auto profile = atLimb();
    REQUIRE(profile != nullptr);
    auto limb = std::find_if(profile->pixels.begin(), profile->pixels.end(),
                             [](const auto &pixel) { return pixel.w() >= radius; });
    REQUIRE(limb != profile->pixels.end());
    CHECK(limb->x() > limb->z());
    CHECK(limb->x() < .5f);
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "Deep umbra leaves the profile cache available for illuminated receivers")
{
    system.beginFrame();
    for (int i = 0; i < 32; ++i)
        CHECK_FALSE(cache.find(system, atmosphere, 6400, 10000 + i * 100, .00465, 0, 1));

    auto nearLimb = [&] { return cache.find(system, atmosphere, 6400, 10000, .00465, 6000, 6300); };
    auto pastFocus = [&] { return cache.find(system, atmosphere, 6400, 384400, .00465, 0, 1); };
    CHECK_FALSE(nearLimb());
    CHECK_FALSE(pastFocus());
    waitForWorker();
    system.beginFrame();
    CHECK(nearLimb());
    CHECK(pastFocus());
    CHECK_FALSE(cache.find(system, atmosphere, 6400, 10000, .00465, 0, 1));
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "Eclipse workers publish a shared row only between displays")
{
    system.beginViewGroup();
    system.beginFrame();
    CHECK_FALSE(find(384400));
    waitForWorker();
    system.beginFrame();
    CHECK_FALSE(find(384400));
    system.endViewGroup();
    system.beginFrame();
    auto profile = find(384400);
    REQUIRE(profile != nullptr);
    CHECK(find(384400.01) == profile);
    CHECK(profile->pixels.front().x() > profile->pixels.front().y());
    CHECK_FALSE(find(384700));
    waitForWorker();
    system.beginFrame();
    auto replacement = find(384700);
    REQUIRE(replacement != nullptr);
    CHECK(replacement != profile);
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "Moving eclipses refresh the profile before the previous row expires")
{
    system.beginFrame();
    CHECK_FALSE(find(384400));
    waitForWorker();
    system.beginFrame();
    auto first = find(384400);
    REQUIRE(first != nullptr);
    CHECK(find(384460) == first);
    CHECK(find(384470) == first);
    waitForWorker();
    system.beginFrame();
    auto next = find(384520);
    REQUIRE(next != nullptr);
    CHECK(next != first);
    CHECK_FALSE(find(385000));
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "Moving receivers reuse narrow profiles until the refracted contact moves")
{
    constexpr double angle = .0001 / 800000;
    system.beginFrame();
    CHECK_FALSE(find(800000, angle));
    waitForWorker();
    system.beginFrame();
    auto profile = find(800000.001, angle * 1.000001);
    REQUIRE(profile != nullptr);
    CHECK(find(800000.002, angle) == profile);
    CHECK_FALSE(find(800000.30, angle));
    CHECK_FALSE(find(800000, angle * 2));
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "A grazing ray crossing the focus invalidates a narrow eclipse profile")
{
    atmosphere.rayleighCoeff.setZero();
    atmosphere.absorptionCoeff.setZero();
    atmosphere.mieCoeff.setZero();
    // At 0.021747 rad bending, 14 m of motion moves the grazing ray
    // from 0.15 m before the axis to 0.15 m beyond it.
    constexpr double focus = 294376.51555;
    constexpr double angle = .0001 / focus;
    system.beginFrame();
    CHECK_FALSE(find(focus - .007, angle));
    waitForWorker();
    system.beginFrame();
    auto before = find(focus - .007, angle);
    REQUIRE(before != nullptr);
    CHECK(before->pixels.front().x() == 0);
    CHECK_FALSE(find(focus + .007, angle));
    waitForWorker();
    system.beginFrame();
    auto after = find(focus + .007, angle);
    REQUIRE(after != nullptr);
    CHECK(after->pixels.front().x() > 1);
}

TEST_CASE_FIXTURE(EclipseCacheFixture, "A full eclipse cache preserves rows used by the first eye")
{
    system.beginFrame();
    for (int i = 0; i < 32; ++i)
        CHECK_FALSE(find(384400 + i * 100));
    waitForWorker();
    system.beginViewGroup();
    system.beginFrame();
    auto profile = find(384400);
    REQUIRE(profile != nullptr);
    CHECK_FALSE(find(387600));
    system.beginFrame();
    CHECK(find(384400) == profile);
    system.endViewGroup();
}

TEST_CASE("A sub-annulus stellar disk stays visible through a nearly inert atmosphere")
{
    auto atmosphere         = earth();
    atmosphere.refractivity = 1.e-14f;
    atmosphere.rayleighCoeff.setZero();
    atmosphere.absorptionCoeff.setZero();
    atmosphere.mieCoeff.setZero();
    constexpr double radius       = 6378.1366;
    constexpr double distance     = 384400;
    constexpr double sourceRadius = .01;
    auto profile = celestia::engine::GetEclipseProfile(
        atmosphere,
        radius,
        distance,
        sourceRadius / distance);
    REQUIRE(profile != nullptr);
    for (const auto &pixel : profile->pixels)
    {
        double r        = pixel.w();
        double expected = celestia::engine::DiscVisibility(sourceRadius, radius, r);
        CHECK((pixel.head<3>().array() - expected).abs().maxCoeff() < 1.e-4);
    }
}

TEST_CASE("Oblique eclipse axes preserve transverse displacement at lunar distances")
{
    const Eigen::Vector3d axis(.6, .8, 0);
    const Eigen::Vector3d offset = Eigen::Vector3d(.8, -.6, 0) * .0001;
    EclipseShadow shadow;
    const auto [axial, radial] = shadow.setAxis(offset - 384400 * axis, axis);
    CHECK(std::abs(axial - 384400) < 1.e-9);
    CHECK(std::abs(radial - offset.norm()) < 1.e-9);
    CHECK((shadow.origin.cast<double>() - offset).norm() < 1.e-9);
}

TEST_CASE("A model sees half the solar disc at the surface horizon")
{
    using celestia::engine::SolarDiscAboveHorizon;
    CHECK(SolarDiscAboveHorizon(0, 6378, 6378, .00465) == doctest::Approx(.5));
    CHECK(SolarDiscAboveHorizon(-40, 6377.88, 6378, .00465) == 1.0);
    CHECK(SolarDiscAboveHorizon(40, 6377.88, 6378, .00465) == 0.0);
    const double axial = 4 * .00465 * 6378;
    CHECK(SolarDiscAboveHorizon(axial, 6378, 6378, .00465) == doctest::Approx(.5));
    CHECK(SolarDiscAboveHorizon(axial, 6377.50353, 6378, .00465) == 0.0);
    CHECK(SolarDiscAboveHorizon(32.31663, 1737.266637, 1737.4, .00465) == 0.0);
    CHECK(SolarDiscAboveHorizon(32.31665, 1737.266637, 1737.4, .00465) == 0.0);
    CHECK(SolarDiscAboveHorizon(1, 0, .48, .5) ==
          doctest::Approx(1.0 - std::pow(std::asin(.48) / std::asin(.5), 2)));
}

TEST_CASE("A large apparent sun still eclipses a model beyond the planar profile")
{
    EclipseShadow shadow;
    shadow.setRadii(6378, 3000, .5);
    const double profileEdge = 6378 + 136 + shadow.sourceRadius;
    CHECK(celestia::engine::SolarDiscAboveHorizon(3000, profileEdge, 6378, .5) < .95);
    CHECK_FALSE(shadow.modelProfileFits());

    shadow.setRadii(6378, 3000, .00465);
    CHECK(shadow.modelProfileFits());
}

TEST_CASE("A distant model transit projects both discs into the same plane")
{
    EclipseShadow shadow;
    const auto [depth, offset] = shadow.setModelAxis({250000, 0, 75000000}, {0, 0, 150000000});
    const double visible = celestia::engine::DiscVisibility(depth * .00465, 70000, offset);
    CHECK(visible == doctest::Approx(1.0 - std::pow(70000.0 / 348750.0, 2)));
}

TEST_CASE("A grazing model eclipse preserves sub-metre limb offsets on large planets")
{
    constexpr double radius = 24764;
    EclipseShadow shadow;
    const auto [axial, offset] = shadow.setAxis({std::sqrt(radius * radius - 16), 0, -4},
                                                Eigen::Vector3d::UnitZ());
    shadow.setRadii(radius, axial, .000155);
    shadow.limbOffset = static_cast<float>(offset - radius);
    CHECK(celestia::engine::SolarDiscAboveHorizon(shadow.sourceRadius / shadow.sunAngularRadius,
                                                 radius + shadow.limbOffset, radius, shadow.sunAngularRadius) == 0.0);
    // Outside the angular horizon blend the geometric penumbra can still
    // be narrower than the spacing between adjacent float coordinates.
    shadow.setRadii(1188, .4, .00008);
    shadow.limbOffset = -.00004f;
    CHECK(celestia::engine::SolarDiscAboveHorizon(shadow.sourceRadius / shadow.sunAngularRadius,
                                                 1188.0 + shadow.limbOffset, 1188, shadow.sunAngularRadius) == 0.0);
}

TEST_CASE("Model eclipses distinguish polar and equatorial grazing rays")
{
    const Eigen::Vector3d axes(6378, 6357, 6378);
    const auto axis = Eigen::Vector3d::UnitZ();
    EclipseShadow shadow;
    shadow.setAxis({0, 6370, -1000}, axis);
    auto polar = shadow.projectLimb(axes, Eigen::Quaterniond::Identity(), {0, 6370, -1000}, axis).second;
    CHECK(celestia::engine::DiscVisibility(4.65, 6378, polar) == 1.0);
    shadow.setAxis({6370, 0, -1000}, axis);
    auto equatorial = shadow.projectLimb(axes, Eigen::Quaterniond::Identity(), {6370, 0, -1000}, axis).second;
    CHECK(celestia::engine::DiscVisibility(4.65, 6378, equatorial) == 0.0);
}

TEST_CASE("A central oblate transit blocks the projected area from either axis")
{
    const Eigen::Vector3d axes(60268, 54364, 60268);
    const double source = 1.1 * axes.x();
    const double expected = 1.0 - axes.x() * axes.y() / (source * source);
    for (const Eigen::Vector3d offset : {Eigen::Vector3d(0, 0, 0), Eigen::Vector3d(1, 0, 0), Eigen::Vector3d(0, 1, 0)})
    {
        EclipseShadow shadow;
        const auto [depth, distance] = shadow.projectLimb(axes, Eigen::Quaterniond::Identity(),
            offset - 1.e7 * Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitZ(), source / 1.e7);
        CHECK(celestia::engine::DiscVisibility(depth * source / 1.e7 * shadow.angularScale,
                                              axes.x(), distance) == doctest::Approx(expected));
    }
}

TEST_CASE("A centered solar disc can extend beyond just the polar limbs")
{
    EclipseShadow shadow;
    constexpr double angle = 650.0 / 1.e7;
    const auto [depth, offset] = shadow.projectLimb({1000, 500, 1000}, Eigen::Quaterniond::Identity(),
        {0, 0, -1.e7}, Eigen::Vector3d::UnitZ(), angle);
    // Integrating the uncovered caps of the 650 km disc outside the 1000 x 500 km ellipse.
    CHECK(celestia::engine::SolarDiscAboveHorizon(depth, offset, 1000, angle * shadow.angularScale)
          == doctest::Approx(0.151456177));
}

TEST_CASE("An off-center oblate eclipse stays continuous at the projected minor radius")
{
    auto visibility = [](double radius)
    {
        EclipseShadow shadow;
        const double angle = radius / 1.e7;
        const auto [depth, offset] = shadow.projectLimb({1000, 500, 1000}, Eigen::Quaterniond::Identity(),
            {0, 100, -1.e7}, Eigen::Vector3d::UnitZ(), angle);
        return celestia::engine::SolarDiscAboveHorizon(depth, offset, 1000, angle * shadow.angularScale);
    };
    CHECK(visibility(499.999) == doctest::Approx(visibility(500.001)).epsilon(1.e-5));
}

TEST_CASE("Oblate model eclipses project the solar disc and mesh into the same space")
{
    const Eigen::Vector3d axes(60268, 54364, 60268);
    const double angle = 1.01 * .00049;
    const Eigen::Vector3d direction(std::sin(angle), std::cos(angle), 0);
    EclipseShadow shadow;
    auto [axial, offset] = shadow.projectLimb(axes, Eigen::Quaterniond::Identity(), {-60268, 0, 0}, direction);
    CHECK(celestia::engine::SolarDiscAboveHorizon(axial, offset, axes.x(), .00049 * shadow.angularScale) == 0.0);

    const Eigen::Vector3d center = Eigen::Vector3d(axes.x(), axes.y(), 0) / std::sqrt(2.0);
    const Eigen::Vector3d tangent = Eigen::Vector3d(axes.x(), -axes.y(), 0).normalized() * .1;
    shadow.projectLimb(axes, Eigen::Quaterniond::Identity(), center, Eigen::Vector3d::UnitZ());
    const Eigen::Vector3f projected = shadow.worldToSphere * tangent.cast<float>();
    CHECK(std::abs(projected.dot(shadow.origin.normalized())) < 1.e-7f);
}

TEST_CASE("Mid-latitude model eclipses use forward distance to the ellipsoid limb")
{
    const Eigen::Vector3d axes(60268, 54364, 60268);
    const Eigen::Vector3d displacement(-40380, -40380, 0);
    const Eigen::Vector3d direction = Eigen::Vector3d(-1.06, 1, 0).normalized();
    EclipseShadow shadow;
    CHECK(shadow.setAxis(displacement, direction).first < 0.0);
    auto [axial, offset] = shadow.projectLimb(axes, Eigen::Quaterniond::Identity(), displacement, direction);
    CHECK(axial > 0.0);
    CHECK(celestia::engine::DiscVisibility(axial * .00465, axes.maxCoeff(), offset) == 0.0);
}

TEST_CASE("Crossed rays reach receivers beyond the atmospheric limb")
{
    auto atmosphere = earth();
    atmosphere.rayleighCoeff.setZero();
    atmosphere.absorptionCoeff.setZero();
    atmosphere.mieCoeff.setZero();
    auto get = [&](double minimumRadius)
    {
        return celestia::engine::GetEclipseProfile(
            atmosphere, 6378.1366, 800000, .01 / 800000, minimumRadius);
    };
    CHECK(get(12000) == nullptr);
    auto profile = get(9000);
    REQUIRE(profile != nullptr);
    CHECK(profile->radius > 9000);
    CHECK(get(12000) == nullptr);
    CHECK(profile->pixels.back().head<3>().isApprox(Eigen::Vector3f::Ones(), 1.e-5f));
}

TEST_CASE("Narrow refracted contacts move continuously across distance cache bins")
{
    auto atmosphere = earth();
    auto at = [&](double distance)
    {
        return celestia::engine::GetEclipseProfile(atmosphere, 6400, distance, .0001 / 800000);
    };
    auto first  = at(800000);
    auto before = at(800000.30);
    auto after  = at(800000.33);
    REQUIRE(first != nullptr);
    REQUIRE(before != nullptr);
    REQUIRE(after != nullptr);
    // The grazing ray bends by about 0.022 rad: 300 m moves its image
    // about 6.6 m, and the next 30 m should move it less than 2 m.
    CHECK(before->radius - first->radius > .005f);
    CHECK(std::abs(after->radius - before->radius) < .002f);
}

TEST_CASE("A transparent refracting atmosphere conserves ray energy")
{
    auto atmosphere = earth();
    atmosphere.rayleighCoeff.setZero();
    atmosphere.absorptionCoeff.setZero();
    atmosphere.mieCoeff.setZero();
    constexpr double radius = 6378.1366;
    auto profile = celestia::engine::GetEclipseProfile(atmosphere, radius, 384400, .00465);
    REQUIRE(profile != nullptr);
    double       deficit = 0;
    const double step    = profile->radius / (profile->pixels.size() - 1);
    for (unsigned int i = 1; i < profile->pixels.size(); ++i)
    {
        double low  = (1 - profile->pixels[i - 1].x()) * (i - 1) * step;
        double high = (1 - profile->pixels[i].x()) * i * step;
        deficit += (low + high) * step;
    }
    const double expected = std::pow(1 + atmosphere.refractivity, 2);
    CHECK(std::abs(deficit / (radius * radius) - expected) < .002);
}

TEST_CASE("Only active eclipse extinction layers require a scale height")
{
    Atmosphere atmosphere;
    atmosphere.refractivity = .000277f;
    atmosphere.refractionScaleHeight = 8;
    auto profile = [&] { return celestia::engine::GetEclipseProfile(atmosphere, 6400, 384400, .00465); };
    auto clear = profile();
    REQUIRE(clear != nullptr);
    CHECK(clear->pixels.front().x() > 0);
    atmosphere.rayleighCoeff = earth().rayleighCoeff;
    CHECK_FALSE(profile());
    atmosphere.rayleighScaleHeight = 8.5f;
    auto gas = profile();
    REQUIRE(gas != nullptr);
    CHECK(gas->pixels.front().x() > gas->pixels.front().z());
    atmosphere.mieAbsorption.x() = .01f;
    CHECK_FALSE(profile());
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
    constexpr double radius = 6378.1366;
    CHECK_FALSE(celestia::engine::ReadEclipseRefraction(invalid, atmosphere, radius));
    AssociativeArray ducting;
    ducting.addValue("Refractivity", Value(.01));
    CHECK_FALSE(celestia::engine::ReadEclipseRefraction(ducting, atmosphere, radius));
    CHECK(atmosphere.refractivity == doctest::Approx(.000277).scale(0));
    for (double height : { std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           1.e100, 1.0 })
    {
        AssociativeArray settings;
        settings.addValue("RefractionScaleHeight", Value(height));
        CHECK_FALSE(celestia::engine::ReadEclipseRefraction(settings, atmosphere, radius));
        CHECK(atmosphere.refractionScaleHeight == 8);
    }
    AssociativeArray disabled;
    disabled.addValue("Refractivity", Value(0.));
    REQUIRE(celestia::engine::ReadEclipseRefraction(disabled, atmosphere, radius));
    CHECK(atmosphere.refractivity == 0);
}
