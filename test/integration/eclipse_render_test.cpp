// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "offscreen_gl.h"

#include <array>
#include <celengine/atmosphere.h>
#include <celengine/eclipse.h>
#include <celengine/framebuffer.h>
#include <celengine/glsupport.h>
#include <celengine/lightenv.h>
#include <celengine/shadermanager.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <cmath>
#include <doctest.h>
#include <numbers>

namespace
{
using EclipseGL = OffscreenGLContext;

Atmosphere
eclipseEarth()
{
    Atmosphere atmosphere;
    atmosphere.refractivity          = .000277f;
    atmosphere.refractionScaleHeight = 8;
    atmosphere.rayleighCoeff         = Eigen::Vector3f(.004847f, .01149f, .02870f);
    atmosphere.rayleighScaleHeight   = 8.5f;
    atmosphere.mieCoeff.setConstant(.01f);
    atmosphere.mieScaleHeight        = 1.2f;
    atmosphere.absorptionCoeff       = Eigen::Vector3f(.00407f, .00254f, .00001f);
    return atmosphere;
}
} // namespace

TEST_CASE("Eclipse GPU finite-disc visibility and atmospheric color")
{
    EclipseGL                   context;
    ShaderManager               shaders;
    const std::array<float, 12> positions{ -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1 };
    auto                        buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span(positions)));
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleStrip);
    quad.addVertexBuffer(
        buffer,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        celestia::gl::VertexObject::DataType::Float);
    glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, 0, 0, 1);
    glVertexAttrib3f(CelestiaGLProgram::TangentAttributeIndex, 1, 0, 0);
    ShaderProperties properties;
    properties.nLights    = 1;
    properties.lightModel = LightingModel::PerPixelSpecularModel;
    properties.setEclipseShadowCountForLight(0, 1);
    LightingState lights;
    lights.nLights              = 1;
    lights.eyePos_obj           = Eigen::Vector3f(0, 0, 3);
    lights.lights[0].color      = Color::White;
    lights.lights[0].irradiance = 1;
    LightingState::EclipseShadowVector shadows(1);
    lights.shadows[0]         = &shadows;
    shadows[0].direction      = Eigen::Vector3f::UnitZ();
    shadows[0].casterRadius   = 3;
    shadows[0].sourceRadius   = 1;
    auto draw                 = [&](float separation, float scale = 1.f)
    {
        shadows[0].origin = Eigen::Vector3f(-separation, 0, 0);
        auto *program     = shaders.getShader(properties);
        REQUIRE(program != nullptr);
        program->use();
        GLint current;
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        REQUIRE(glGetUniformLocation(static_cast<GLuint>(current), "eclipseLinearOutput") >= 0);
        Eigen::Matrix4f projection = Eigen::Matrix4f::Identity();
        projection(2, 2)           = 0;
        program->setMVPMatrices(projection, Eigen::Matrix4f::Identity());
        program->setLightParameters(lights, Color::White, Color::Black, Color::Black, false, 1.0f);
        program->shininess = 32.f;
        glActiveTexture(GL_TEXTURE7);
        program->setEclipseShadowParameters(
            lights,
            Eigen::Vector3f::Constant(scale),
            Eigen::Quaternionf::Identity());
        GLint active;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        REQUIRE(active == GL_TEXTURE7);
        quad.draw(4);
        Eigen::Vector4f pixel;
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        REQUIRE(pixel.allFinite());
        return Eigen::Vector3f(pixel.head<3>());
    };
    for (unsigned int i = 0; i <= 40; ++i)
    {
        float  distance = i * .1f;
        auto   value    = draw(distance);
        double expected = celestia::engine::DiscVisibility(1, 3, distance);
        CHECK(std::abs(value.x() - expected) < 2.e-5);
        CHECK(value.x() == value.y());
        CHECK(value.y() == value.z());
    }
    shadows[0].casterRadius = .5f;
    CHECK(std::abs(draw(0).x() - .75f) < 1.e-6f);
    // The umbral apex is between the sublunar surface and Earth's center.
    shadows[0].direction = -Eigen::Vector3f::UnitZ();
    shadows[0].setRadii(1737, 377000, .00465);
    CHECK(draw(0).x() > .01f);
    CHECK(draw(0, 6378).isZero());
    shadows[0].direction = Eigen::Vector3f::UnitZ();
    shadows[0].setRadii(6378.1366, 384400, .0001 / 384400);
    CHECK(std::abs(draw(shadows[0].casterRadius).x() - .5f) < .001f);
    auto profile = celestia::engine::GetEclipseProfile(eclipseEarth(), 6378.1366, 384400, .00465);
    REQUIRE(profile != nullptr);
    shadows[0].setRadii(6378.1366, 384400, .00465);
    shadows[0].profile        = profile;
    for (float distance : { 0.f, 1000.f, 3000.f, 4500.f, 6500.f, 8000.f, 9000.f })
    {
        float           x = std::clamp(distance / profile->radius, 0.f, 1.f)
                            * (celestia::engine::EclipseProfileSize - 1);
        unsigned int    a = static_cast<unsigned int>(x);
        unsigned int    b = std::min(a + 1, celestia::engine::EclipseProfileSize - 1);
        Eigen::Vector3f expected
            = profile->pixels[a].head<3>() * (1 - (x - a)) + profile->pixels[b].head<3>() * (x - a);
        auto actual = draw(distance);
        for (int c = 0; c < 3; ++c)
            CHECK(std::abs(actual[c] - expected[c]) < expected[c] * .003f + 1.e-7f);
    }
    const auto umbra = draw(1000);
    CHECK(umbra.x() > umbra.y() * 5);
    celestia::gl::sRGBRendering = false;
    auto legacy                 = draw(1000);
    CHECK(std::abs(legacy.x() - std::pow(umbra.x(), 1.f / 2.2f)) < 1.e-5f);
    celestia::gl::sRGBRendering = true;
    properties.nLights = lights.nLights = 2;
    lights.lights[1]                    = lights.lights[0];
    lights.shadows[1]                   = &shadows;
    properties.setEclipseShadowCountForLight(1, 1);
    CHECK((draw(1000) - 2 * umbra).norm() < 1.e-7f);
    properties.nLights = lights.nLights = 1;
    shadows[0].profile.reset();
    CHECK(draw(1000).isZero());

    const auto originalShadow = shadows[0];
    auto       transparent    = eclipseEarth();
    transparent.rayleighCoeff.setZero();
    transparent.absorptionCoeff.setZero();
    transparent.mieCoeff.setZero();
    for (double sourceRadius : { .01, .0001 })
    {
        CAPTURE(sourceRadius);
        auto focused = celestia::engine::GetEclipseProfile(
            transparent,
            6378.1366,
            384400,
            sourceRadius / 384400);
        REQUIRE(focused != nullptr);
        shadows[0].setRadii(6378.1366, 384400, sourceRadius / 384400);
        shadows[0].profile        = focused;
        const float peak          = focused->pixels.front().x();
        CHECK(std::abs(draw(0).x() - peak) < peak * .001f);
        // At tangency the integral of 1/r over the source disk is 2/pi
        // times its value for a centered disk.
        CHECK(std::abs(draw(static_cast<float>(sourceRadius)).x() / peak - 2 / std::numbers::pi)
              < .02);
        const float nearAxis = draw(static_cast<float>(2 * sourceRadius)).x();
        CHECK(nearAxis > peak * .2f);
        CHECK(nearAxis < peak * .3f);
        // Outside the narrow peak both images contribute, but the stellar
        // disk is much smaller than the 5 km offset for either source.
        const float offAxis = draw(5).x();
        CHECK(offAxis > 1.f);
        CHECK(offAxis < 5.f);
        CHECK(std::abs(draw(focused->radius * 1.1f).x() - 1.f) < 1.e-5f);
    }
    // Just before focus, the grazing ray lands 2 km from the axis. Beyond
    // the 1 km disk's outer contact the magnification still falls as 1/r.
    constexpr double beforeFocus = 294284.55;
    shadows[0].profile = celestia::engine::GetEclipseProfile(
        transparent, 6400, beforeFocus, 1 / beforeFocus);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(draw(0).isZero());
    CHECK(std::abs(draw(5).x() / draw(10).x() - 2.f) < .05f);

    shadows[0].profile = celestia::engine::GetEclipseProfile(
        transparent, 6378.1366, 800000, .01 / 800000);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(draw(9000).x() > 1.f);
    CHECK(draw(12000).x() == 1.f);

    transparent.refractivity = 1.e-14f;
    shadows[0].profile = celestia::engine::GetEclipseProfile(
        transparent, 6378.1366, 384400, .01 / 384400);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(draw(6378.1266f).x() < .01f);
    CHECK(std::abs(draw(6378.1366f).x() - .5f) < .02f);
    CHECK(draw(6378.1466f).x() > .99f);

    // A contact rounded into the penumbra must not light the preceding
    // kilometers of umbra through interpolation with a distant sample.
    shadows[0].profile = celestia::engine::GetEclipseProfile(
        transparent, 6400, 384400, .0012 / 384400);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(draw(6399).isZero());
    CHECK(draw(6401).x() == 1.f);

    const double axialDistance = std::sqrt(384400.0 * 384400.0 - 9898.0 * 9898.0);
    shadows[0].setRadii(6378.1366, axialDistance, .00465);
    shadows[0].profile.reset();
    const float grazing = draw(9898 - 1737).x();
    CHECK(grazing < 1.f);
    shadows[0].profile = celestia::engine::GetEclipseProfile(
        transparent, 6378.1366, axialDistance, .00465);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(std::abs(draw(9898 - 1737).x() - grazing) < .0001f);

    auto refracting = transparent;
    refracting.refractivity = 1.e-6f;
    refracting.refractionScaleHeight = .1f;
    refracting.rayleighScaleHeight = .1f;
    refracting.mieScaleHeight = .1f;
    shadows[0].profile = celestia::engine::GetEclipseProfile(refracting, 6400, 384400, .01 / 384400);
    REQUIRE(shadows[0].profile != nullptr);
    // Weak bending displaces the ray landing at the limb by about six
    // scale heights, giving a radial magnification of roughly 1 / (1 + 6).
    CHECK(std::abs(draw(6400).x() - 1.f / 7) < .01f);
    CHECK(draw(6401.4f).x() > .99f);

    // A much taller scattering layer must not dilute the bending gradient.
    refracting.refractivity = 1.e-8f;
    refracting.refractionScaleHeight = .01f;
    refracting.rayleighScaleHeight = 8.f;
    shadows[0].profile = celestia::engine::GetEclipseProfile(refracting, 6400, 384400, .001 / 384400);
    REQUIRE(shadows[0].profile != nullptr);
    CHECK(std::abs(draw(6400).x() - 1.f / 6) < .01f);

    auto thin = transparent;
    thin.rayleighScaleHeight = 8;
    thin.mieScaleHeight = 1;
    thin.mieCoeff.setConstant(.05f);
    shadows[0].profile = celestia::engine::GetEclipseProfile(thin, 6400, 384400, .01 / 384400);
    REQUIRE(shadows[0].profile != nullptr);
    for (double altitude : { 1.5, 2.5, 4.0, 6.0 })
    {
        // Independently integrate extinction along a nearly straight tangent ray.
        double opticalDepth = 0;
        for (double x = .25; x < 800; x += .5)
            opticalDepth += .05 * std::exp(6400 - std::hypot(6400 + altitude, x));
        CHECK(std::abs(draw(static_cast<float>(6400 + altitude)).x() - std::exp(-opticalDepth))
              < .01);
    }
    shadows[0] = originalShadow;

    FramebufferObject target(
        1,
        1,
        FramebufferObject::Attachment::Color | FramebufferObject::Attachment::Meter,
        1,
        true);
    REQUIRE(target.isValid());
    REQUIRE(target.bind());
    shadows[0].profile = profile;
    for (float exposure : { 2.0f, 4.0f })
    {
        CAPTURE(exposure);
        shaders.setCameraExposure(exposure);
        shaders.setPhysicalLightScale(1.0f / exposure);
        const auto      display = draw(1000);
        Eigen::Vector4f physical;
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, physical.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        REQUIRE(physical.allFinite());
        for (int c = 0; c < 3; ++c)
        {
            CHECK(
                std::abs(display[c] - exposure * umbra[c]) < exposure * umbra[c] * .003f + 1.e-7f);
            CHECK(std::abs(physical[c] - umbra[c]) < umbra[c] * .003f + 1.e-7f);
        }
    }
}

TEST_CASE("Eclipse GPU shader combinations compile")
{
    EclipseGL     context;
    ShaderManager shaders;
    for (unsigned int variant = 0; variant < 16; ++variant)
    {
        CAPTURE(variant);
        ShaderProperties properties;
        properties.nLights = 2;
        properties.lightModel
            = LightingModel::PerPixelSpecularModel | LightingModel::LunarLambertModel;
        properties.texUsage = TexUsage::DiffuseTexture | TexUsage::SpecularTexture
                              | TexUsage::Scattering | TexUsage::NightTexture;
        properties.setEclipseShadowCountForLight(0, 3);
        properties.setEclipseShadowCountForLight(1, 1);
        if (variant & 1)
            properties.texUsage |= TexUsage::NormalTexture;
        if (variant & 2)
        {
            properties.texUsage |= TexUsage::RingShadowTexture;
            properties.setRingShadowForLight(0, true);
        }
        if (variant & 4)
        {
            properties.texUsage |= TexUsage::CloudShadowTexture;
            properties.setCloudShadowForLight(1, true);
        }
        if (variant == 7)
            properties.texUsage |= TexUsage::ShadowMapTexture;
        if ((variant >= 8 && variant < 12) || variant >= 14)
        {
            properties.lightModel                      = LightingModel::AtmosphereModel;
            properties.multipleScattering              = variant >= 14;
            properties.separateRayleighMieScaleHeights = (variant & 1) != 0;
            if (variant & 2)
                properties.effects = LightingEffects::AtmosphereDualSource;
        }
        else if (variant >= 12)
        {
            properties.effects = LightingEffects::SurfaceEmission;
            if (variant == 13)
                properties.texUsage |= TexUsage::EmissiveTexture;
        }
        auto *program = shaders.getShader(properties);
        REQUIRE(program != nullptr);
        program->use();
        GLint current;
        glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        CHECK(glGetUniformLocation(static_cast<GLuint>(current), "eclipseLinearOutput") >= 0);
    }
}

TEST_CASE("Planet shadows on rings retain linear falloff on the unlit side only")
{
    EclipseGL context;
    ShaderManager shaders;
    const std::array<float, 12> positions{ -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1 };
    auto buffer = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array,
                                               std::as_bytes(std::span(positions)));
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleStrip);
    quad.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
                         celestia::gl::VertexObject::DataType::Float);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    for (bool screen : { false, true })
    {
        CAPTURE(screen);
        ShaderProperties rings;
        rings.lightModel = LightingModel::RingIllumModel;
        rings.nLights = 1;
        rings.setEclipseShadowCountForLight(0, 1);
        if (screen)
            rings.texUsage |= TexUsage::ScreenRing;
        auto *program = shaders.getShader(rings);
        REQUIRE(program != nullptr);
        program->use();
        // Both paths sample (0, 0, 1) at the pixel center.
        Eigen::Matrix4f projection = Eigen::Matrix4f::Identity();
        projection(2, 2) = 0;
        program->setMVPMatrices(projection, Eigen::Matrix4f::Identity());
        program->ringRadius = 1;
        if (screen)
        {
            program->ringPass = 1;
            Eigen::Matrix3f fromPixel = Eigen::Matrix3f::Identity();
            fromPixel(0, 2) = -.5f;
            fromPixel(1, 2) = .5f;
            program->ringFromPixel = fromPixel;
        }
        program->lights.diffuse[0] = Eigen::Vector3f::Ones();
        auto &shadow = program->shadows[0][0];
        shadow.falloff = -100;
        shadow.maxDepth = 1;
        for (float side : { -1.f, 1.f })
        {
            CAPTURE(side);
            program->lights.direction[0] = Eigen::Vector3f(0, 0, side);
            program->eyePosition = Eigen::Vector3f(0, 0, 1 + 2 * side);
            for (int i = -10; i <= 30; ++i)
            {
                const float radius = .99f + i * .0005f;
                CAPTURE(radius);
                shadow.texGenS = Eigen::Vector4f(0, 0, .3f * radius, .5f);
                shadow.texGenT = Eigen::Vector4f(0, 0, .4f * radius, .5f);
                quad.draw(4);
                Eigen::Vector4f pixel;
                glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
                REQUIRE(glGetError() == GL_NO_ERROR);
                const float expected = side > 0 ? 1.f : std::clamp(i * .05f, 0.f, 1.f);
                CHECK((pixel.head<3>().array() - expected).abs().maxCoeff() < 3.e-5f);
                CHECK(pixel.w() == 1.f);
            }
        }
    }
}
