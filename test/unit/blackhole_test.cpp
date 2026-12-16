#include <algorithm>
#include <cmath>
#include <numbers>
#include <sstream>

#include <doctest.h>

#include <celengine/blackhole.h>
#include <celengine/blackholesky.h>
#include <celengine/meshmanager.h>
#include <celengine/pointstarrenderer.h>
#include <celengine/stardbbuilder.h>
#include <celengine/texmanager.h>
#include <celengine/urlmanager.h>

using celestia::engine::BlackHoleLens;

TEST_CASE("All-sky lens candidates follow the observer and brightness cutoff")
{
    using namespace celestia::engine;
    GeometryPaths geometry;
    TexturePaths textures;
    UrlManager urls;
    StarDatabaseBuilder builder(geometry, textures, urls);
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream catalog(R"(
        1 { RA 0 Dec 0 Distance 10 SpectralType "G2V" AbsMag 4 }
        2 { RA 180 Dec 0 Distance 10 SpectralType "G2V" AbsMag 4 }
    )");
    REQUIRE(builder.load(catalog, {}));
    auto db = builder.finish();
    REQUIRE(db->size() == 2);
    struct Sources final : PointStarRenderer
    {
        std::vector<float> flux;
        void process(const Star&, float, float value) override { flux.push_back(value); }
    };
    BlackHoleSky sky;
    auto query = [&](float x, float cutoff)
    {
        Sources sources;
        sky.renderStars(*db, sources, Eigen::Vector3f(x, 0, 0), cutoff);
        return sources.flux;
    };
    auto both = query(0, 0);
    REQUIRE(both.size() == 2);
    CHECK(query(0, 0) == both);
    SUBCASE("Replay keeps offscreen secondary images, large glows and close stars")
    {
        sky.lens.update(1.0 / 12.0);
        sky.lens.direction = Eigen::Vector3f::UnitX();
        Sources sources;
        sources.obsPos.setZero();
        sources.viewNormal = sky.lens.direction;
        sources.lensScreenX = Eigen::Vector3f::UnitY();
        sources.lensScreenY = Eigen::Vector3f::UnitZ();
        auto replay = [&](float primary, float secondary)
        {
            sources.flux.clear();
            sources.lensPointOnlyFlux = primary * both.front();
            sources.lensMinimumFlux = secondary * both.front();
            sky.renderStars(*db, sources, Eigen::Vector3f::Zero(), 0);
            return sources.flux.size();
        };
        CHECK(replay(200, 200) == 1);
        CHECK(replay(200, 1) == 2);
        CHECK(replay(1, 200) == 2);
        sources.SolarSystemMaxDistance = 11;
        CHECK(replay(200, 200) == 2);
    }
    CHECK(query(0, 2 * both.front()).empty());
    auto near = query(5, 2 * both.front());
    REQUIRE(near.size() == 1);
    CHECK(near.front() == doctest::Approx(4 * both.front()).scale(0));
}

TEST_CASE("Schwarzschild shadow and weak-field Einstein radius")
{
    BlackHoleLens lens;
    lens.update(1.0e-4);
    CHECK(lens.shadow() == doctest::Approx(2.598076e-4).scale(0).epsilon(0.0001));
    CHECK(lens.image(0.0f).angle == doctest::Approx(std::sqrt(2.0e-4)).scale(0).epsilon(0.01));
    auto primary = lens.image(0.2f);
    CHECK(primary.angle > 0.2f);
    CHECK(primary.magnification == doctest::Approx(1.0f).epsilon(0.001));
}

TEST_CASE("Both stellar images stay outside the shadow and straddle the Einstein ring")
{
    BlackHoleLens lens;
    for (double ratio : {0.00001, 0.01, 0.1, 0.5, 0.66})
    {
        lens.update(ratio);
        REQUIRE(std::is_sorted(lens.angles().begin(), lens.angles().end()));
        auto ring = lens.image(0.0f);
        for (float beta : {0.01f, 0.25f, 1.0f, 2.0f})
        {
            auto primary = lens.image(beta);
            auto secondary = lens.image(-beta);
            CHECK(primary.angle > ring.angle);
            CHECK(secondary.angle < ring.angle);
            CHECK(secondary.angle > lens.shadow());
            CHECK(primary.magnification > 0.0f);
            CHECK(secondary.magnification > 0.0f);
        }
    }
}

TEST_CASE("At twice the Schwarzschild radius the shadow subtends about 134 degrees")
{
    BlackHoleLens lens;
    lens.update(0.5);
    CHECK(lens.shadow() * 360 / std::numbers::pi == doctest::Approx(133.4325).epsilon(0.0001));
}

TEST_CASE("Lens flux culling retains detectable images across the sky")
{
    BlackHoleLens lens;
    for (double ratio : {1.0e-6, 0.001, 1.0 / 12.0, 0.5, 0.666})
    {
        lens.update(ratio);
        float previous = lens.image(0.0f).angle;
        for (int i = 0; i <= 8192; ++i)
        {
            float beta = std::numbers::pi_v<float> * i / 8192;
            auto secondary = lens.image(-beta);
            REQUIRE(secondary.angle <= previous);
            auto limits = lens.gainLimits(std::cos(beta));
            REQUIRE(secondary.magnification <= limits.secondary);
            REQUIRE(lens.image(beta).magnification <= limits.primary);
            previous = secondary.angle;
        }
    }
}
