// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <future>
#include <numbers>
#include <sstream>

#include <doctest.h>

#include <celengine/dsodb.h>
#include <celengine/dsodbbuilder.h>
#include <celengine/galaxy.h>
#include <celengine/galaxylight.h>
#include <celengine/meshmanager.h>
#include <celengine/render.h>
#include <celengine/resourcesystem.h>
#include <celengine/urlmanager.h>
#include <celrender/galaxyvolumerenderer.h>

TEST_CASE("Galaxy catalogs opt into volume rendering independently of sprite templates")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    UrlManager urls;
    DSODatabaseBuilder builder(geometry, urls);
    const auto models = std::filesystem::path(__FILE__).parent_path().parent_path() / "data";
    std::istringstream catalog(R"(
        Galaxy "Classic" { Type "Sb" AbsMag -20 }
        Galaxy "Halo" { Type "E3" Radius 10000 AbsMag -20 GalaxyRenderer "Volumetric" }
        Galaxy "Sprite" { Type "E3" Radius 10000 AbsMag -20 }
        Galaxy "Procedural" { Type "Sb" AbsMag -20 GalaxyRenderer "Volumetric" }
        Galaxy "Override" { Type "Sb" AbsMag -20 GalaxyRenderer "Sprite" GalaxyModel "disk.gal" }
        Galaxy "Measured" { Type "Sb" AbsMag -20 Radius <pc> 22000 Distance <pc> 800000 GalaxyModel "disk.gal" }
        Galaxy "Host" { Type "SBc" AbsMag -20 Radius 50000 Distance 27720 GalaxyModel "host.gal" }
        Galaxy "Other" { Type "SBc" AbsMag -20 Radius 50000 Distance 2000000 GalaxyModel "host.gal" }
        Galaxy "Missing" { Type "Sb" AbsMag -20 GalaxyModel "missing-model.gal" }
    )");
    REQUIRE(builder.load(catalog, models));
    auto db = builder.finish();
    auto galaxy = [&](std::string_view name) -> const Galaxy& {
        auto* obj = db->find(name, false);
        REQUIRE(obj != nullptr);
        return static_cast<const Galaxy&>(*obj);
    };
    CHECK(galaxy("Classic").getGalaxyModel() == nullptr);
    const auto& halo = galaxy("Halo");
    CHECK(halo.getCullingRadius() == halo.getRadius() * GalaxyLightModel(halo.getGalaxyType()).spheroidRadius());
    CHECK(halo.getBoundingSphereRadius() == halo.getRadius());
    CHECK(galaxy("Sprite").getCullingRadius() == halo.getRadius());
    auto hit = [&](double x) {
        Eigen::Vector3d start = halo.getPosition() + Eigen::Vector3d(x, 0, 2) * halo.getRadius();
        double distance, cosine;
        return halo.pick({ start, -Eigen::Vector3d::UnitZ() }, distance, cosine, true);
    };
    CHECK(hit(.68));
    CHECK_FALSE(hit(.72));
    CHECK(galaxy("Override").getGalaxyModel() == nullptr);
    auto definition = [&](std::string_view name) -> const GalaxyModel& {
        const auto* result = galaxy(name).getGalaxyModel();
        REQUIRE(result != nullptr);
        return *result;
    };
    CHECK(definition("Missing").profile == definition("Procedural").profile);
    CHECK(definition("Missing").patternPhase == definition("Procedural").patternPhase);
    CHECK(definition("Host").luminosityScale == 1.0);
    CHECK(definition("Host").profile.dustMultiplier == 2.f);
    CHECK(definition("Other").luminosityScale == doctest::Approx(std::pow(2000. / 1950., 2)));
    const auto& measured = galaxy("Measured");
    const auto& profile = definition("Measured").profile;
    CHECK(definition("Measured").luminosityScale == doctest::Approx(std::pow(800. / 778., 2)));
    CHECK(profile.diskScale == doctest::Approx(.2f));
    CHECK(profile.bulgeRadius == doctest::Approx(.05f));
    GalaxyLightModel model(measured.getGalaxyType(), profile);
    CHECK(model.diskBulgeFraction() == doctest::Approx(.25f));
    CHECK(model.hasExtinction());
}

TEST_CASE("Modify Galaxy changes the renderer without replacing the catalog object")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    UrlManager urls;
    DSODatabaseBuilder builder(geometry, urls);
    std::istringstream stock(R"(
        Galaxy "Host:Alias" { Type "SBc" Position [ 1 2 3 ] Radius 50000 AbsMag -20.6 Detail 0.5 }
        Nebula "Cloud" { Radius 10 }
    )");
    REQUIRE(builder.load(stock, {}));
    std::istringstream extras(R"(
        Modify Galaxy "Missing" { GalaxyRenderer "Volumetric" }
        Modify Galaxy "Cloud" { GalaxyRenderer "Volumetric" }
        Modify Galaxy "Alias" { GalaxyModel "host.gal" }
    )");
    const auto models = std::filesystem::path(__FILE__).parent_path().parent_path() / "data";
    REQUIRE(builder.load(extras, models));
    std::stringstream patch;
    float dust = 2.f;
    bool volumetric = true;
    SUBCASE("Enabling volumes preserves the custom profile")
    {
        patch << R"(Modify Galaxy "Host" { GalaxyRenderer "Volumetric" })";
    }
    SUBCASE("Invalid overrides leave the last valid model intact")
    {
        REQUIRE(std::filesystem::is_regular_file(models / "galaxies" / "invalid-dust.gal"));
        patch << R"(
            Modify Galaxy "Host" { GalaxyRenderer "Typo" }
            Modify Galaxy "Host" { GalaxyModel "missing-model.gal" }
            Modify Galaxy "Host" { GalaxyModel "invalid-dust.gal" }
        )";
    }
    SUBCASE("A valid model replaces the profile")
    {
        patch << R"(Modify Galaxy "Host" { GalaxyModel "clear-disk.gal" })";
        dust = 0.f;
    }
    SUBCASE("Sprite explicitly disables volumes")
    {
        patch << R"(Modify Galaxy "Host" { GalaxyRenderer "Sprite" })";
        volumetric = false;
    }
    REQUIRE(builder.load(patch, models));
    auto db = builder.finish();
    REQUIRE(db->size() == 2);
    const auto* host = db->find("Host", false);
    REQUIRE(host != nullptr);
    CHECK(host == db->find("Alias", false));
    const auto& galaxy = static_cast<const Galaxy&>(*host);
    REQUIRE(galaxy.hasVolume() == volumetric);
    if (galaxy.hasVolume())
        CHECK(galaxy.getGalaxyModel()->profile.dustMultiplier == dust);
    CHECK(galaxy.getGalaxyType() == GalaxyType::SBc);
    CHECK(galaxy.getPosition() == Eigen::Vector3d(1, 2, 3));
    CHECK(galaxy.getRadius() == 50000.f);
    CHECK(galaxy.getAbsoluteMagnitude() == -20.6f);
    CHECK(galaxy.getDetail() == .5f);
}

TEST_CASE("Galaxy dust scales optical depth without changing stellar emission")
{
    using namespace celestia::engine;
    GalaxyProfile profile{ .dustMultiplier = 2.f };
    CHECK(GalaxyPhotometry::find(GalaxyType::Sb, profile) == nullptr);
    GalaxyLightModel normal(GalaxyType::Sb);
    GalaxyLightModel dense(GalaxyType::Sb, profile);
    GalaxyLightModel clear(GalaxyType::Sb, { .dustMultiplier = 0.f });
    CHECK_FALSE(clear.hasExtinction());
    const Eigen::Vector3f p(.3f, 0.f, .1f);
    auto sample = normal.sample(p);
    REQUIRE(sample.w() > 0.f);
    CHECK(dense.sample(p).w() == doctest::Approx(2.f * sample.w()));
    CHECK(clear.sample(p).w() == 0.f);
    CHECK(dense.sample(p).head<3>() == clear.sample(p).head<3>());
    auto clearTable = clear.buildPhotometry();
    auto denseTable = dense.buildPhotometry();
    clear.releaseRaster();
    dense.releaseRaster();
    const auto edge = Eigen::Vector3f::UnitX();
    const auto face = Eigen::Vector3f::UnitY();
    CHECK(clearTable.light(edge).isApprox(clear.color()));
    CHECK(clearTable.light(edge).isApprox(clearTable.light(face)));
    CHECK(denseTable.light(edge).y() < normal.projectedLight(edge, 16).y());
    CHECK(denseTable.light(edge).y() < denseTable.light(face).y());
}

TEST_CASE("Galaxy volume requests stay empty until the resource worker finishes")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    UrlManager urls;
    DSODatabaseBuilder builder(geometry, urls);
    std::istringstream catalog(R"(
        Galaxy "Disk" { Type "Sb" Radius 50000 AbsMag -20 GalaxyModel "host.gal" }
    )");
    REQUIRE(builder.load(catalog, std::filesystem::path(__FILE__).parent_path().parent_path() / "data"));
    auto db = builder.finish();
    REQUIRE(db->size() == 1);
    const auto& disk = static_cast<const Galaxy&>(*db->getDSO(0));

    Renderer renderer;
    celestia::render::GalaxyVolumeRenderer volumes(renderer);
    ResourceSystem system(1);
    std::promise<void> gate;
    system.submit([wait = gate.get_future().share()] { wait.wait(); });
    system.beginViewGroup();
    system.beginFrame();
    CHECK(volumes.request(disk, system) == nullptr);
    gate.set_value();
    std::promise<void> loaded;
    system.submit([&loaded] { loaded.set_value(); });
    loaded.get_future().wait();
    system.beginFrame();
    CHECK(volumes.request(disk, system) == nullptr);
    system.endViewGroup();
    system.beginViewGroup();
    system.beginFrame();
    volumes.purgeStale(system);
    auto point = [&] { return volumes.request(disk, system, decltype(volumes)::Detail::Point); };
    auto* ready = point();
    REQUIRE(ready != nullptr);
    system.beginFrame();
    CHECK(volumes.request(disk, system) == ready);
    system.endViewGroup();

    for (int i = 0; i < 3; ++i)
    {
        system.beginFrame();
        volumes.purgeStale(system);
        CHECK(point() == ready);
    }
    system.beginFrame();
    CHECK(volumes.request(disk, system) == nullptr);
    CHECK(point() != nullptr);
    std::promise<void> rebuilt;
    system.submit([&rebuilt] { rebuilt.set_value(); });
    rebuilt.get_future().wait();
    system.beginFrame();
    CHECK(point() != nullptr);
    CHECK(volumes.request(disk, system) != nullptr);
    system.beginFrame();
    system.beginFrame();
    volumes.purgeStale(system);
    CHECK(point() == nullptr);
}

TEST_CASE("Stock galaxy points remain available while their volumes load")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    UrlManager urls;
    DSODatabaseBuilder builder(geometry, urls);
    std::istringstream catalog(R"(
        Galaxy "Disk" { Type "Sb" AbsMag -20 GalaxyRenderer "Volumetric" }
        Galaxy "Halo" { Type "E5" AbsMag -20 GalaxyRenderer "Volumetric" }
        Galaxy "Cloud" { Type "Irr" AbsMag -20 GalaxyRenderer "Volumetric" }
    )");
    REQUIRE(builder.load(catalog, {}));
    auto db = builder.finish();
    REQUIRE(db->size() == 3);

    Renderer renderer;
    celestia::render::GalaxyVolumeRenderer volumes(renderer);
    using Detail = decltype(volumes)::Detail;
    ResourceSystem system(1);
    system.beginFrame();
    for (unsigned int i = 0; i < db->size(); ++i)
    {
        const auto& galaxy = static_cast<const Galaxy&>(*db->getDSO(i));
        auto* point = volumes.request(galaxy, system, Detail::Point);
        CHECK(point != nullptr);
        CHECK(volumes.request(galaxy, system, Detail::Prewarm) == nullptr);
        CHECK(volumes.request(galaxy, system, Detail::Resolved) == nullptr);
        CHECK(volumes.request(galaxy, system, Detail::Point) == point);
    }
}

TEST_CASE("Galaxy point sources do not compete for raster slots")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    UrlManager urls;
    DSODatabaseBuilder builder(geometry, urls);
    std::stringstream catalog;
    for (int i = 0; i < 25; ++i)
        catalog << "Galaxy \"Disk" << i << "\" { Type \"S0\" Radius <pc> " << 20000 + i * 100
                << " AbsMag -20 GalaxyModel \"clear-disk.gal\" }\n";
    REQUIRE(builder.load(catalog, std::filesystem::path(__FILE__).parent_path().parent_path() / "data"));
    auto db = builder.finish();
    REQUIRE(db->size() == 25);
    Renderer renderer;
    celestia::render::GalaxyVolumeRenderer volumes(renderer);
    ResourceSystem system(1);
    auto disk = [&](int i) -> const Galaxy& { return static_cast<const Galaxy&>(*db->getDSO(i)); };
    using Detail = decltype(volumes)::Detail;
    auto waitForWorker = [&]
    {
        std::promise<void> loaded;
        system.submit([&loaded] { loaded.set_value(); });
        loaded.get_future().wait();
    };
    system.beginFrame();
    for (int i = 0; i < 25; ++i)
    {
        REQUIRE(volumes.request(disk(i), system, Detail::Point) == nullptr);
        waitForWorker();
    }
    system.beginFrame();
    for (int i = 0; i < 25; ++i)
        REQUIRE(volumes.request(disk(i), system, Detail::Point) != nullptr);
    system.beginFrame();
    for (int i = 0; i < 24; ++i)
        REQUIRE(volumes.request(disk(i), system, Detail::Prewarm) != nullptr);
    CHECK(volumes.request(disk(24), system) == nullptr);
    waitForWorker();
    system.beginFrame();
    CHECK(volumes.request(disk(24), system) != nullptr);
    for (int i = 0; i < 25; ++i)
        CHECK(volumes.request(disk(i), system, Detail::Point) != nullptr);
}

TEST_CASE("Only a host galaxy uses a face-on reference for internal observers")
{
    using celestia::engine::galaxyReferenceDirection;
    Eigen::Vector3d toSun(27720, 0, 0);
    CHECK(galaxyReferenceDirection(toSun, 50000).isApprox(Eigen::Vector3f::UnitY()));
    CHECK(galaxyReferenceDirection(toSun, 10000).isApprox(Eigen::Vector3f::UnitX()));
}

TEST_CASE("An unresolved elliptical core preserves flux across a pixel")
{
    using celestia::engine::GalaxyLightModel;
    GalaxyLightModel model(GalaxyType::E0);
    GalaxyLightModel::Components widths, amplitudes;
    constexpr int radius = 8;
    int extent = static_cast<int>(std::ceil(radius * model.spheroidRadius()));
    model.filteredSpheroid(1.f / radius, widths, amplitudes);
    for (double shift : { 0., .25, .5 })
    {
        CAPTURE(shift);
        double flux = 0;
        for (int y = -extent; y <= extent; ++y)
            for (int x = -extent; x <= extent; ++x)
            {
                double r = std::hypot(x + shift, y + shift) / radius;
                if (r >= model.spheroidRadius())
                    continue;
                double z = std::sqrt(model.spheroidRadius() * model.spheroidRadius() - r * r);
                for (std::size_t i = 0; i < widths.size(); ++i)
                {
                    double s = widths[i];
                    flux += amplitudes[i] * std::exp(-.5 * r * r / (s * s))
                            * std::sqrt(2 * std::numbers::pi) * s * std::erf(z / (std::sqrt(2.) * s));
                }
            }
        CHECK(flux / (radius * radius) == doctest::Approx(1.).scale(0).epsilon(.01));
    }
}

TEST_CASE("An edge-on S0 core is stable when a step straddles the nucleus")
{
    celestia::engine::GalaxyLightModel model(GalaxyType::S0);
    Eigen::Vector3f origin(2, 0, 0);
    Eigen::Vector3f direction(-1, 0, 0);
    float reference = model.integrate(origin, direction, 192).y();
    REQUIRE(reference > 0);
    for (int steps : { 63, 64, 65 })
        CHECK(model.integrate(origin, direction, steps).y() == doctest::Approx(reference).scale(0).epsilon(.01));
}

TEST_CASE("Stock galaxy photometry matches integrated disk light across inclinations")
{
    using namespace celestia::engine;
    CHECK(GalaxyPhotometry::find(GalaxyType::Sb, GalaxyProfile{ .diskScale = .24f }) == nullptr);
    for (auto type : { GalaxyType::S0, GalaxyType::Sb, GalaxyType::SBc })
    {
        GalaxyProfile profile{ .branchedArms = type == GalaxyType::SBc };
        const auto* table = GalaxyPhotometry::find(type, profile);
        REQUIRE(table != nullptr);
        GalaxyLightModel disk(type, profile);
        auto generated = disk.buildPhotometry();
        for (const Eigen::Vector3f view : { Eigen::Vector3f(1, 0, 0), Eigen::Vector3f(0, 1, 0),
                                            Eigen::Vector3f(.8f, -.45f, -.3f) })
            CHECK(table->light(view).isApprox(generated.light(view), .0001f));
    }
}

TEST_CASE("Branched galaxy disks redistribute light without changing intrinsic luminosity")
{
    using namespace celestia::engine;
    GalaxyLightModel primary(GalaxyType::SBc);
    GalaxyLightModel branched(GalaxyType::SBc, GalaxyProfile{ .branchedArms = true });
    double light = 0;
    double difference = 0;
    for (std::size_t i = 0; i < branched.data().size(); ++i)
    {
        const auto& cell = branched.data()[i];
        light += cell.head<3>().sum();
        difference += std::abs(cell.y() - primary.data()[i].y());
    }
    CHECK(difference > .1 * light);
    double area = 4 * branched.bounds().x() * branched.bounds().z();
    CHECK(light * area / branched.data().size() + branched.diskBulgeFraction() == doctest::Approx(1.0));
}

TEST_CASE("Irregular galaxy populations preserve integrated color and luminosity across patterns")
{
    using namespace celestia::engine;
    for (unsigned int pattern = 0; pattern < 4; ++pattern)
    {
        CAPTURE(pattern);
        GalaxyLightModel model(GalaxyType::Irr, { .irregularPattern = pattern });
        Eigen::Vector3d sum = Eigen::Vector3d::Zero();
        double minColor = 1;
        double maxColor = 1;
        for (const auto& cell : model.data())
        {
            sum += cell.head<3>().cast<double>();
            if (cell.y() > 0)
            {
                double color = cell.x() / cell.y();
                minColor = std::min(minColor, color);
                maxColor = std::max(maxColor, color);
            }
        }
        sum *= 8. / model.data().size();
        CHECK(sum.y() == doctest::Approx(1.).scale(0).epsilon(1e-5));
        CHECK(sum.isApprox(GalaxyLightModel::irregularColor().cast<double>(), 1e-5));
        CHECK(minColor < .9);
        CHECK(maxColor > 1.3);
    }
}

TEST_CASE("Galaxy disk light tapers beyond the catalog radius")
{
    for (auto type : { GalaxyType::S0, GalaxyType::Sb })
    {
        celestia::engine::GalaxyLightModel disk(type, { .bulgeFraction = 0 });
        auto light = [&](float r) { return disk.sample(Eigen::Vector3f(r, 0, 0)).y(); };
        CHECK(light(1.f) > 0);
        CHECK(light(1.f) < light(.7f));
        CHECK(light(1.15f) < .1f * light(1.f));
        CHECK(light(disk.bounds().x()) == 0);
    }
}

TEST_CASE("Compact galaxy bulges retain their light in reference photometry")
{
    using namespace celestia::engine;
    GalaxyLightModel model(GalaxyType::Sb, { .bulgeRadius = .001f, .bulgeFraction = 1 });
    float light = model.buildPhotometry().light(Eigen::Vector3f::UnitY()).y();
    CHECK(light > .1f);
    CHECK(light <= 1.05f);
    CHECK(light == doctest::Approx(model.projectedLight(Eigen::Vector3f::UnitY()).y()).scale(0).epsilon(.1));
}

TEST_CASE("Compact disks without bulges retain their light with negligible dust")
{
    using namespace celestia::engine;
    GalaxyLightModel model(GalaxyType::S0, { .diskScale = .04f, .bulgeFraction = 0.f, .dustMultiplier = .001f });
    auto table = model.buildPhotometry();
    for (const Eigen::Vector3f view : { Eigen::Vector3f(1, 0, 0), Eigen::Vector3f(0, 1, 0) })
        CHECK(table.light(view).y() == doctest::Approx(1.f).epsilon(.05).scale(0));
}

TEST_CASE("Disk bulges preserve their flux and projected Sersic shape")
{
    struct Profile
    {
        GalaxyType type;
        double index;
        double bn;
        double re;
        double logBD;
    };
    for (auto [type, index, bn, re, logBD] : {
             Profile{ GalaxyType::S0, 1.67, 3.01323, .12 * .22, -.54 },
             Profile{ GalaxyType::Sa, 2.56, 4.79080, .31 * .30, -.34 },
             Profile{ GalaxyType::Sb, 2, 3.67206, .21 * .30, -.60 },
             Profile{ GalaxyType::SBc, 1.78, 3.23279, .22 * .30, -1.06 } })
    {
        CAPTURE(index);
        celestia::engine::GalaxyLightModel model(type);
        constexpr int bins = 2048;
        double radius = model.spheroidRadius();
        double flux = 0;
        for (int i = 0; i < bins; ++i)
        {
            double r = (i + .5) * radius / bins;
            flux += 4 * std::numbers::pi * r * r * model.spheroidDensity(static_cast<float>(r * r)) * radius / bins;
        }
        CHECK(flux == doctest::Approx(1 / (1 + std::pow(10., -logBD))).scale(0).epsilon(0.0001));

        auto intensity = [&](double r)
        {
            double step = std::sqrt(radius * radius - r * r) / bins;
            double sum = 0;
            for (int i = 0; i < bins; ++i)
            {
                double z = (i + .5) * step;
                sum += model.spheroidDensity(static_cast<float>(r * r + z * z));
            }
            return 2 * step * sum;
        };
        double ie = intensity(re);
        REQUIRE(ie > 0);
        for (double r : { .004, .02, .08, 4 * re, std::min(.45, 8 * re) })
        {
            double expected = std::exp(-bn * (std::pow(r / re, 1 / index) - 1));
            CHECK(intensity(r) / ie == doctest::Approx(expected).scale(0).epsilon(.015));
        }
    }
}

TEST_CASE("Elliptical galaxy projection follows a normalized n=4 Sersic profile")
{
    celestia::engine::GalaxyLightModel model(GalaxyType::E0);
    auto intensity = [&model](float radius)
    {
        return model.integrate(Eigen::Vector3f(radius, 0, model.spheroidRadius()), -Eigen::Vector3f::UnitZ()).y();
    };

    constexpr float re = 0.25f;
    auto ie = intensity(re);
    REQUIRE(ie > 0);
    for (float r : { 0.003f, 0.01f, 0.05f, 0.1f, 0.4f, 0.7f, 0.85f, 1.f, 1.25f })
    {
        double expected = std::exp(-7.66925 * (std::pow(r / re, 0.25) - 1));
        CHECK(intensity(r) / ie == doctest::Approx(expected).scale(0).epsilon(0.04));
    }

    CHECK(intensity(.99f * model.spheroidRadius()) < 1e-4f * intensity(1.f));
    constexpr int bins = 16384;
    float dr = model.spheroidRadius() / bins;
    double flux = 0;
    for (int i = 0; i < bins; ++i)
    {
        float r = (static_cast<float>(i) + 0.5f) * dr;
        flux += 2 * std::numbers::pi * r * intensity(r) * dr;
    }
    CHECK(flux == doctest::Approx(1.0).epsilon(0.0001));
}
