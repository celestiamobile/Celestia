// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include <doctest.h>

#include <celastro/astro.h>
#include <celengine/octreebuilder.h>
#include <celengine/staroctree.h>
#include <celephem/orbit.h>

namespace
{

struct Handler : celestia::engine::StarHandler
{
    unsigned int count{};
    float irradiance{};
    void process(const Star&, float, float brightness) override
    {
        ++count;
        irradiance = brightness;
    }
};

struct Traits
{
    using ObjectType = Star;
    using PrecisionType = float;
    static Eigen::Vector3f getPosition(const Star& star) { return star.getPosition(); }
    static float getRadius(const Star&) { return 0.0f; }
    static float getMagnitude(const Star& star) { return star.getAbsoluteMagnitude(); }
    static float getLuminosityBound(const Star& star) { return celestia::engine::starLuminosityBound(star); }
    static float applyDecay(float factor) { return factor; }
};

struct Fixture
{
    using Processor = celestia::engine::StarOctreeVisibleObjectsProcessor;
    std::array<Processor::PlaneType, 5> planes{
        Processor::PlaneType(Eigen::Vector3f::UnitZ(), 1000000.0f),
        Processor::PlaneType(Eigen::Vector3f::UnitZ(), 1000000.0f),
        Processor::PlaneType(Eigen::Vector3f::UnitZ(), 1000000.0f),
        Processor::PlaneType(Eigen::Vector3f::UnitZ(), 1000000.0f),
        Processor::PlaneType(Eigen::Vector3f::UnitZ(), 1000000.0f),
    };
    Handler handler;
    const float minimumIrradiance{ celestia::astro::magToIrradiance(4.0f) };
    Processor processor{ &handler, Eigen::Vector3f::Zero(), planes, minimumIrradiance };
};

} // namespace

TEST_SUITE_BEGIN("Star culling");

TEST_CASE("Distant subtree pruning retains exceptional descendants and skips ordinary faint stars")
{
    namespace engine = celestia::engine;
    struct Counter : Fixture::Processor
    {
        using Fixture::Processor::Processor;
        unsigned int visited{};
        void process(const Star& star)
        {
            ++visited;
            Fixture::Processor::process(star);
        }
    };

    Fixture fixture;
    auto details = StarDetails::GetStarDetails(engine::StellarClass(engine::SpectralClass::Barycenter));
    std::vector<Star> stars;
    for (int i = 0; i < 4; ++i)
    {
        if (i == 3)
            StarDetails::setOrbit(details, std::make_shared<celestia::ephem::FixedOrbit>(Eigen::Vector3d::UnitX()));
        Star& star = stars.emplace_back(i, details);
        star.setPosition(Eigen::Vector3f(97.0f + 2.0f * i, 1.0f, 1.0f));
        star.setAbsoluteMagnitude(6.0f);
        if (i == 1)
            star.setExtinction(-0.1f);
    }
    auto tree = engine::makeDynamicOctree<Traits>(
        std::move(stars), Eigen::Vector3f(100, 0, 0), 4.0f, -10.0f, 1)->build();
    Counter visual(&fixture.handler, Eigen::Vector3f::Zero(), fixture.planes,
                   celestia::astro::magToIrradiance(12.0f), { 5.0f, fixture.minimumIrradiance });
    tree->processDepthFirst(visual);
    CHECK(visual.visited == 2);
    CHECK(fixture.handler.count == 2);
}

TEST_CASE("The visual cutoff preserves nearby, orbiting and extinction-brightened stars")
{
    using celestia::engine::StellarClass, celestia::engine::SpectralClass;
    Fixture fixture;
    auto details = StarDetails::GetStarDetails(StellarClass(SpectralClass::Barycenter));
    Star star(1, details);
    star.setAbsoluteMagnitude(6.0f);
    constexpr float preciseRange = 5.0f;
    const float visualCutoff = star.getApparentIrradiance(1.0f);
    Fixture::Processor visual{ &fixture.handler, Eigen::Vector3f::Zero(), fixture.planes,
                               fixture.minimumIrradiance, { preciseRange, visualCutoff } };
    for (float distance : { 2.0f, preciseRange, 6.0f })
    {
        CAPTURE(distance);
        star.setPosition(Eigen::Vector3f(distance, 0, 0));
        REQUIRE(star.getApparentIrradiance(distance) >= fixture.minimumIrradiance);
        REQUIRE(star.getApparentIrradiance(distance) < visualCutoff);
        REQUIRE(fixture.processor.checkNode(star.getPosition(), 0.0f, star.getAbsoluteMagnitude()));
        REQUIRE(visual.checkNode(star.getPosition(), 0.0f, star.getAbsoluteMagnitude()));
        fixture.handler.count = 0;
        visual.process(star);
        CHECK(fixture.handler.count == (distance <= preciseRange ? 1 : 0));
    }

    StarDetails::setOrbit(details, std::make_shared<celestia::ephem::FixedOrbit>(Eigen::Vector3d::UnitX()));
    Star binary(2, details);
    binary.setAbsoluteMagnitude(star.getAbsoluteMagnitude());
    binary.setPosition(star.getPosition());
    visual.process(binary);
    CHECK(fixture.handler.count == 1);
    star.setExtinction(-1.0f);
    visual.process(star);
    CHECK(fixture.handler.count == 2);

    // The center is outside the range but the node overlaps it.
    star.setExtinction(0.0f);
    REQUIRE(visual.checkNode(star.getPosition(), 1.5f, star.getAbsoluteMagnitude()));
    star.setPosition(Eigen::Vector3f(4.5f, 0, 0));
    visual.process(star);
    CHECK(fixture.handler.count == 3);
}

TEST_CASE("The visual cutoff preserves stars rounded onto the nearby boundary")
{
    using celestia::engine::StellarClass, celestia::engine::SpectralClass;
    Fixture fixture;
    Star star(1, StarDetails::GetStarDetails(StellarClass(SpectralClass::Barycenter)));
    star.setAbsoluteMagnitude(6.0f);
    star.setPosition(Eigen::Vector3f(1.0f, 0.00035f, 0.0f));
    REQUIRE(star.getPosition().squaredNorm() > 1.0f);
    REQUIRE(star.getPosition().norm() == 1.0f);
    Fixture::Processor visual{ &fixture.handler, Eigen::Vector3f::Zero(), fixture.planes,
                               fixture.minimumIrradiance, { 1.0f, star.getApparentIrradiance(0.5f) } };
    REQUIRE(visual.checkNode(star.getPosition(), 0.0f, star.getAbsoluteMagnitude()));
    visual.process(star);
    CHECK(fixture.handler.count == 1);
}

TEST_CASE("A sparse octant keeps nearby stars on its original split plane")
{
    using celestia::engine::StellarClass, celestia::engine::SpectralClass;
    Fixture fixture;
    auto details = StarDetails::GetStarDetails(StellarClass(SpectralClass::Barycenter));
    std::vector<Star> stars;
    stars.emplace_back(1, details);
    stars.emplace_back(2, details);
    stars[0].setPosition(Eigen::Vector3f(1000, 2000, 2000));
    stars[0].setAbsoluteMagnitude(5.0f);
    stars[1].setPosition(Eigen::Vector3f::Zero());
    stars[1].setAbsoluteMagnitude(20.0f);
    auto tree = celestia::engine::makeDynamicOctree<Traits>(
        std::move(stars), Eigen::Vector3f::Constant(1000.0f), 1.0e9f, -10.0f, 1)->build();
    Fixture::Processor visual{ &fixture.handler, Eigen::Vector3f(999.5f, 2000, 2000), fixture.planes,
                               celestia::astro::magToIrradiance(6.0f), { 1.0f, celestia::astro::magToIrradiance(3.0f) } };
    tree->processDepthFirst(visual);
    CHECK(fixture.handler.count == 1);
}

TEST_CASE("Magnitude prefilter retains stars rounded onto the visibility boundary")
{
    Fixture fixture;
    Star star;
    star.setPosition(Eigen::Vector3f(celestia::astro::LY_PER_PARSEC<float>, 0, 0));
    // At one parsec, this positive magnitude rounds onto -5 even with excess precision.
    star.setAbsoluteMagnitude(std::numeric_limits<float>::min());
    float distance = star.getPosition().norm();
    float minimumIrradiance = celestia::astro::absMagToIrradiance(0.0f, celestia::astro::lightYearsToKilometers(distance));
    Fixture::Processor processor{ &fixture.handler, Eigen::Vector3f::Zero(), fixture.planes, minimumIrradiance };
    REQUIRE(star.getApparentMagnitude(star.getPosition().norm()) == -5.0f);
    REQUIRE(star.getApparentIrradiance(distance) == minimumIrradiance);
    REQUIRE(processor.checkNode(star.getPosition(), 0.0f, 0.0f));
    processor.process(star);
    CHECK(fixture.handler.count == 1);
    CHECK(fixture.handler.irradiance == minimumIrradiance);
    star.setAbsoluteMagnitude(100.0f);
    processor.process(star);
    CHECK(fixture.handler.count == 1);
}

TEST_CASE("Magnitude prefilter does not discard extinction-brightened stars")
{
    for (float distance : { 0.5f, 10.0f })
    {
        CAPTURE(distance);
        Fixture fixture;
        Star star;
        star.setPosition(Eigen::Vector3f(distance, 0, 0));
        star.setAbsoluteMagnitude(20.0f);
        star.setExtinction(-100.0f);
        REQUIRE(fixture.processor.checkNode(star.getPosition(), 0.01f, 0.0f));
        float irradiance = star.getApparentIrradiance(distance);
        REQUIRE(irradiance >= fixture.minimumIrradiance);
        fixture.processor.process(star);
        CHECK(fixture.handler.count == 1);
        CHECK(fixture.handler.irradiance == irradiance);
    }
}

TEST_CASE("Extinction corrections preserve representable stellar irradiance")
{
    struct Sample
    {
        float absoluteMagnitude;
        float extinction;
        float distance;
    };
    for (const auto& sample : std::array{
             Sample{ 20.0f, -10.0f, 10.0f },
             Sample{ -80.0f, 12.0f, 10.0f },
             Sample{ 120.0f, -12.0f, 10.0f },
             Sample{ 116.0f, -35.0f, celestia::astro::LY_PER_PARSEC<float> },
             Sample{ -100.0f, 0.0f, 10000.0f },
             Sample{ -100.0f, 0.001f, 10000.0f },
             Sample{ -100.0f, 12.0f, 10.0f },
         })
    {
        CAPTURE(sample.absoluteMagnitude);
        CAPTURE(sample.extinction);
        CAPTURE(sample.distance);
        Star star;
        star.setAbsoluteMagnitude(sample.absoluteMagnitude);
        star.setExtinction(sample.extinction);
        float expected = celestia::astro::magToIrradiance(star.getApparentMagnitude(sample.distance));
        float actual = star.getApparentIrradiance(sample.distance);
        REQUIRE(std::isfinite(expected));
        REQUIRE(expected > 0.0f);
        REQUIRE(std::isfinite(actual));
        CHECK(actual / expected == doctest::Approx(1.0f));
    }
}

TEST_CASE("Positive extinction preserves conservative irradiance culling")
{
    for (float magnitude : { 0.0f, celestia::astro::SOLAR_ABSMAG, 20.0f })
    {
        CAPTURE(magnitude);
        for (float distance : { 0.5f, celestia::astro::LY_PER_PARSEC<float>, 10.0f })
        {
            CAPTURE(distance);
            Star star;
            star.setPosition(Eigen::Vector3f(distance, 0, 0));
            star.setAbsoluteMagnitude(magnitude);
            float unextincted = star.getApparentIrradiance(distance);
            for (float extinction : { std::numeric_limits<float>::min(), 0.0001f, 0.1f })
            {
                CAPTURE(extinction);
                Fixture fixture;
                star.setExtinction(extinction);
                float irradiance = star.getApparentIrradiance(distance);
                REQUIRE(std::isfinite(irradiance));
                REQUIRE(irradiance > 0.0f);
                CHECK(irradiance <= unextincted);
                Fixture::Processor processor{ &fixture.handler, Eigen::Vector3f::Zero(), fixture.planes, irradiance };
                REQUIRE(processor.checkNode(star.getPosition(), 0.0f, magnitude));
                processor.process(star);
                CHECK(fixture.handler.count == 1);
                CHECK(fixture.handler.irradiance == irradiance);
            }
        }
    }
}

TEST_SUITE_END();
