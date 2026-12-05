// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <doctest.h>

#include <vector>
#include <numbers>

#include <celastro/astro.h>
#include <celengine/body.h>
#include <celengine/curveplot.h>
#include <celengine/lightenv.h>
#include <celengine/orbitplot.h>
#include <celengine/rendcontext.h>
#include <celengine/shadermanager.h>
#include <celrender/skygriddata.h>
#include <celephem/orbit.h>
#include <celmath/frustum.h>

namespace
{

class MaterialContext : public RenderContext
{
public:
    MaterialContext() : RenderContext(nullptr) {}

    void makeCurrent(const cmod::Material& m) override
    {
        diffuse = convertMaterialColor(m.diffuse);
        specular = convertMaterialColor(m.specular);
        emissive = convertMaterialColor(m.emissive);
        opacity = m.opacity;
    }

    cmod::Color diffuse;
    cmod::Color specular;
    cmod::Color emissive;
    float opacity{ 1.0f };
};

class ScopedSRGBRendering
{
public:
    explicit ScopedSRGBRendering(bool enabled) : previous(celestia::gl::sRGBRendering)
    {
        celestia::gl::sRGBRendering = enabled;
    }

    ~ScopedSRGBRendering()
    {
        celestia::gl::sRGBRendering = previous;
    }

private:
    bool previous;
};

class CurveSink : public CurvePlotSink
{
public:
    struct Vertex { Eigen::Vector4d position; float opacity; };
    void setup(const Color&) override { vertices.clear(); }
    void finish() override {}
    void vertex(const Eigen::Vector4d& p, float opacity) override { vertices.push_back({ p, opacity }); }
    void end() override {}
    void flush() override {}
    std::vector<Vertex> vertices;
};

class LinearOrbit : public celestia::ephem::Orbit
{
public:
    Eigen::Vector3d positionAtTime(double t) const override { return { t, 0, -10 }; }
    Eigen::Vector3d velocityAtTime(double) const override { return { 1, 0, 0 }; }
    double getPeriod() const override { return 10; }
    double getBoundingRadius() const override { return 100; }
    bool isPeriodic() const override { return periodic; }
    void getValidRange(double& begin, double& end) const override { begin = 0; end = 10; }
    void sample(double start, double end, celestia::ephem::OrbitSampleProc& proc) const override
    {
        for (int i = 0; i <= 16; ++i)
        {
            double t = start + (end - start) * i / 16;
            proc.sample(t, positionAtTime(t), velocityAtTime(t));
        }
    }
    bool periodic{ true };
};

} // namespace

TEST_CASE("Planetshine influence cones retain offscreen lights but reject distant sources")
{
    using celestia::engine::lightInfluenceIntersectsView;
    constexpr double sinAngle = 0.6;
    constexpr double invCosAngle = 1.25;
    CHECK(lightInfluenceIntersectsView(100, 100 * 100, 100, sinAngle, invCosAngle));
    CHECK_FALSE(lightInfluenceIntersectsView(100, 201 * 201, 100, sinAngle, invCosAngle));
    CHECK(lightInfluenceIntersectsView(-99, 0, 100, sinAngle, invCosAngle));
    CHECK_FALSE(lightInfluenceIntersectsView(-100, 0, 100, sinAngle, invCosAngle));
    CHECK_FALSE(lightInfluenceIntersectsView(-101, 0, 100, sinAngle, invCosAngle));
    CHECK_FALSE(lightInfluenceIntersectsView(100, 200 * 200, 100, sinAngle, invCosAngle));
}

TEST_CASE("Shared orbit curves retain double precision time clipping and per-vertex fading")
{
    CurveSink sink;
    CurvePlot plot(sink);
    celestia::math::Frustum frustum(0.8f, 1, 1, 100);
    Eigen::Vector3d normals[4];
    for (unsigned int i = 0; i < 4; ++i)
        normals[i] = frustum.plane(static_cast<celestia::math::FrustumPlane>(i)).normal().cast<double>();
    Eigen::Affine3d transform(Eigen::Translation3d(-1e12, 0, 0));
    plot.render(transform, -1, -100, normals, 0.001, Eigen::Vector4f::Ones());
    CHECK(sink.vertices.empty());
    plot.addSample({ { 1e12, 0, -10 }, 0, { 1, 0, 0 } });
    plot.addSample({ { 1e12 + 1, 0, -10 }, 1, { 1, 0, 0 } });
    for (bool reverse : { false, true })
    {
        plot.renderFaded(transform, -1, -100, normals, 0.001, 0.25, 0.75, Eigen::Vector4f::Ones(),
                         reverse ? 0.75 : 0.25, reverse ? 0.25 : 0.75);
        REQUIRE(sink.vertices.size() > 2);
        CHECK(sink.vertices.front().position.x() == doctest::Approx(0.25));
        CHECK(sink.vertices.back().position.x() == doctest::Approx(0.75));
        CHECK(sink.vertices.front().opacity == doctest::Approx(reverse ? 1 : 0));
        CHECK(sink.vertices.back().opacity == doctest::Approx(reverse ? 0 : 1));
        for (const auto& vertex : sink.vertices)
        {
            CHECK(vertex.position.allFinite());
            CHECK(vertex.position.x() >= 0.25);
            CHECK(vertex.position.x() <= 0.75);
            CHECK(vertex.opacity >= 0);
            CHECK(vertex.opacity <= 1);
        }
    }
}

TEST_CASE("Shared orbit plots maintain moving windows and aperiodic partial trajectories")
{
    CurveSink sink;
    CurvePlot plot(sink);
    LinearOrbit orbit;
    celestia::engine::OrbitPlotOptions options;
    celestia::engine::initializeOrbitPlot(plot, orbit, 100);
    CHECK(plot.startTime() == 90);
    CHECK(plot.endTime() == 100);
    for (double time : { 100.0, 100.1, 125.0, 75.0 })
    {
        CAPTURE(time);
        celestia::engine::updateOrbitPlot(plot, orbit, time, options);
        CHECK(plot.startTime() <= time - 5);
        CHECK(plot.endTime() >= time + 5);
        CHECK(plot.sampleCount() < 60);
    }
    CurvePlot trajectory(sink);
    orbit.periodic = false;
    celestia::engine::initializeOrbitPlot(trajectory, orbit, 5);
    CHECK(trajectory.startTime() == 0);
    CHECK(trajectory.endTime() == 10);
    celestia::math::Frustum frustum(2.5f, 1, 1, 100);
    Eigen::Vector3d normals[4];
    for (unsigned int i = 0; i < 4; ++i)
        normals[i] = frustum.plane(static_cast<celestia::math::FrustumPlane>(i)).normal().cast<double>();
    options.partialTrajectories = true;
    celestia::engine::renderOrbitPlot(trajectory, orbit, 5, options, Eigen::Affine3d::Identity(),
                                     -1, -100, normals, 0.001, Eigen::Vector4f::Ones());
    REQUIRE_FALSE(sink.vertices.empty());
    CHECK(sink.vertices.back().position.x() == doctest::Approx(5));
    options.partialTrajectories = false;
    celestia::engine::renderOrbitPlot(trajectory, orbit, 5, options, Eigen::Affine3d::Identity(),
                                     -1, -100, normals, 0.001, Eigen::Vector4f::Ones());
    CHECK(sink.vertices.back().position.x() == doctest::Approx(10));
}

TEST_CASE("Shared sky grids keep adaptive arcs and front-facing labels finite across poles and longitude wrapping")
{
    celestia::engine::SkyGrid grid;
    grid.labelColor = Color(0.25f, 0.5f, 0.75f);
    for (double fov : { 0.001, 0.8, 2.8 })
    {
        for (double angle : { 0.0, std::numbers::pi / 2, std::numbers::pi, -std::numbers::pi / 2 })
        {
            CAPTURE(fov);
            CAPTURE(angle);
            Eigen::Quaterniond camera(Eigen::AngleAxisd(angle, Eigen::Vector3d::UnitX()));
            auto geometry = celestia::render::buildSkyGridGeometry(fov, 1.6, camera, grid);
            CHECK_FALSE(geometry.arcs.empty());
            CHECK(geometry.arcs.size() < 10000);
            CHECK(geometry.arcs.size() % (celestia::render::SkyGridGeometry::ArcSubdivisions + 1) == 0);
            for (const auto& vertex : geometry.arcs)
            {
                REQUIRE(vertex.allFinite());
                REQUIRE(vertex.norm() == doctest::Approx(1.0f));
            }
            CHECK_FALSE(geometry.labels.empty());
            for (const auto& label : geometry.labels)
            {
                REQUIRE(label.position.allFinite());
                REQUIRE((camera.cast<float>() * label.position).z() < 0);
                REQUIRE_FALSE(label.text.empty());
                REQUIRE(label.color == grid.labelColor);
            }
        }
    }
}

TEST_CASE("Shared object lighting preserves irradiance ordering and legacy dim-light scaling")
{
    float au = celestia::astro::AUtoKilometers(1.0f);
    std::array<LightSource, 3> sources{
        LightSource{ { 0, 0, au }, Color(1.0f, 0.0f, 0.0f), 1.0f, 100 },
        LightSource{ { au, 0, 0 }, Color(0.0f, 1.0f, 0.0f), 3.0f, 200 },
        LightSource{ { 0, au, 0 }, Color(0.0f, 0.0f, 1.0f), 0.00001f, 50 },
    };
    Eigen::Quaternionf rotation(Eigen::AngleAxisf(0.5f, Eigen::Vector3f::UnitZ()));
    LightingState state;
    for (bool linear : { true, false })
    {
        celestia::engine::setupObjectLighting(sources, {}, rotation, Eigen::Vector3f::Ones(),
                                              Eigen::Vector3f::Zero(), true, state, linear);
        REQUIRE(state.nLights == (linear ? 3 : 2));
        CHECK(state.lights[0].color == sources[1].color);
        CHECK(state.lights[1].color == sources[0].color);
        float fraction = 3.0f / 4.00001f;
        float expected = linear ? fraction : std::pow(fraction, std::log(1.0f / 255) / std::log(1.0f / 10000));
        CHECK(state.lights[0].irradiance == doctest::Approx(expected));
        CHECK(state.lights[0].direction_obj.isApprox(rotation * Eigen::Vector3f::UnitX()));
        CHECK(state.lights[0].castsShadows);
        CHECK(state.eyeDir_obj.allFinite());
    }
    sources[0].luminosity = sources[1].luminosity = sources[2].luminosity = 0;
    celestia::engine::setupObjectLighting(sources, {}, rotation, Eigen::Vector3f::Ones(),
                                          Eigen::Vector3f::Zero(), true, state, true);
    CHECK(state.nLights == 0);
}

TEST_CASE("Shared planetshine selects the brightest phased reflector without shadow casting")
{
    Body reflector(nullptr, "Reflector");
    reflector.setGeomAlbedo(0.5f);
    reflector.getSurface().color = Color(0.0f, 1.0f, 0.0f);
    double au = celestia::astro::AUtoKilometers(1.0);
    std::array<LightSource, 1> sources{
        LightSource{ { 0, 0, au }, Color(1.0f, 1.0f, 1.0f), 1, 100 },
    };
    std::array<SecondaryIlluminator, 1> secondary{
        SecondaryIlluminator{ &reflector, { 0, 0, -10000 }, 1000, 0 },
    };
    celestia::engine::setupSecondaryLightSources(secondary, sources);
    CHECK(secondary[0].reflectedIrradiance == doctest::Approx(0.5f).epsilon(0.001));
    LightingState state;
    for (auto lit : { true, false })
    {
        secondary[0].position_v.z() = lit ? -10000 : 10000;
        celestia::engine::setupObjectLighting(sources, secondary, Eigen::Quaternionf::Identity(),
                                              Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero(),
                                              true, state, true);
        REQUIRE(state.nLights == (lit ? 2 : 1));
        if (lit)
        {
            CHECK(state.lights[1].color == reflector.getSurface().color);
            CHECK_FALSE(state.lights[1].castsShadows);
            float irradiance = secondary[0].reflectedIrradiance * 0.55f / 100;
            CHECK(state.lights[1].irradiance == doctest::Approx(irradiance / (1 + irradiance)));
        }
    }
}

TEST_CASE("SSC texture overrides retain already-linear material colors")
{
    ScopedSRGBRendering srgb(true);
    MaterialContext context;
    cmod::Material material;
    material.diffuse = cmod::Color(Color(0.8f, 0.6f, 0.4f).linearize());
    material.specular = cmod::Color(Color(0.3f, 0.2f, 0.1f).linearize());
    material.opacity = 0.37f;

    context.setMaterial(&material, RenderContext::MaterialColorSpace::Linear);
    CHECK(context.diffuse == material.diffuse);
    CHECK(context.specular == material.specular);
    CHECK(context.opacity == material.opacity);

    context.lock();
    cmod::Material meshMaterial;
    context.setMaterial(&meshMaterial, RenderContext::MaterialColorSpace::sRGB);
    context.updateShader(cmod::VertexDescription{}, cmod::PrimitiveGroupType::TriList);
    CHECK(context.getMaterial() == &material);
    CHECK(context.diffuse == material.diffuse);
    CHECK(context.specular == material.specular);
}

TEST_CASE("Authored CMOD colors decode once after a linear override")
{
    ScopedSRGBRendering srgb(true);
    MaterialContext context;
    cmod::Material material;
    material.diffuse = cmod::Color(0.8f, 0.6f, 0.02f);
    material.specular = cmod::Color(0.3f, 0.2f, 0.1f);
    material.emissive = cmod::Color(0.1f, 0.02f, 0.01f);
    material.opacity = 0.37f;

    context.setMaterial(&material, RenderContext::MaterialColorSpace::Linear);
    context.setMaterial(&material, RenderContext::MaterialColorSpace::sRGB);
    CHECK(context.diffuse.red() == doctest::Approx(0.603827f));
    CHECK(context.diffuse.green() == doctest::Approx(0.318547f));
    CHECK(context.diffuse.blue() == doctest::Approx(0.00154799f));
    CHECK(context.specular.red() == doctest::Approx(0.073239f));
    CHECK(context.emissive.green() == doctest::Approx(0.00154799f));
    CHECK(context.opacity == material.opacity);
}

TEST_CASE("Legacy material colors are unchanged for either source color space")
{
    ScopedSRGBRendering srgb(false);
    MaterialContext context;
    cmod::Material material;
    material.diffuse = cmod::Color(0.8f, 0.6f, 0.02f);
    material.specular = cmod::Color(0.3f, 0.2f, 0.1f);
    material.emissive = cmod::Color(0.1f, 0.02f, 0.01f);

    for (auto colorSpace : {RenderContext::MaterialColorSpace::sRGB,
                            RenderContext::MaterialColorSpace::Linear})
    {
        context.setMaterial(&material, colorSpace);
        CHECK(context.diffuse == material.diffuse);
        CHECK(context.specular == material.specular);
        CHECK(context.emissive == material.emissive);
    }
}

TEST_CASE("Eclipse shadows from lights beyond MaxShaderLights are ignored")
{
    // Systems with more stars than the shaders support (#2565) have
    // LightingState::nLights > MaxShaderLights. Setting up the shader
    // properties must only touch the lights the shader actually uses;
    // before the fix this tripped the assert in
    // ShaderProperties::setEclipseShadowCountForLight.
    static_assert(MaxLights > MaxShaderLights);

    std::vector<EclipseShadow> shadows(1);
    LightingState ls;
    ls.nLights = MaxLights;
    for (unsigned int i = 0; i < MaxLights; ++i)
    {
        ls.lights[i].castsShadows = true;
        ls.shadows[i] = &shadows;
    }

    // Constructing the context sets up the per-light shadow properties.
    GLSL_RenderContext context(nullptr, ls, 1.0f, Eigen::Quaternionf::Identity(), nullptr, nullptr);
}
