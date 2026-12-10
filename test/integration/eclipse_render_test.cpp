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
    atmosphere.mieCoeff              = .01f;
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
    shadows[0].penumbraRadius = 4;
    shadows[0].umbraRadius    = 2;
    shadows[0].maxDepth       = 1;
    auto draw                 = [&](float separation)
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
        program->setLightParameters(lights, Color::White, Color::Black, Color::Black);
        program->shininess = 32.f;
        glActiveTexture(GL_TEXTURE7);
        program->setEclipseShadowParameters(
            lights,
            Eigen::Vector3f::Ones(),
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
    shadows[0].penumbraRadius = 1.5f;
    shadows[0].umbraRadius    = -.5f;
    CHECK(std::abs(draw(0).x() - .75f) < 1.e-6f);
    auto profile = celestia::engine::GetEclipseProfile(eclipseEarth(), 6378.1366, 384400, .00465);
    REQUIRE(profile != nullptr);
    shadows[0].penumbraRadius = 6378.1366f + 384400 * .00465f;
    shadows[0].umbraRadius    = 6378.1366f - 384400 * .00465f;
    shadows[0].profile        = profile;
    for (float distance : { 0.f, 1000.f, 3000.f, 4500.f, 6500.f, 8000.f, 9000.f })
    {
        float           x = std::clamp(distance / profile->radius, 0.f, 1.f)
                            * (celestia::engine::EclipseProfileSize - 1);
        unsigned int    a = static_cast<unsigned int>(x);
        unsigned int    b = std::min(a + 1, celestia::engine::EclipseProfileSize - 1);
        Eigen::Vector3f expected
            = profile->transmission[a] * (1 - (x - a)) + profile->transmission[b] * (x - a);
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
    for (unsigned int variant = 0; variant < 14; ++variant)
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
        if (variant >= 8 && variant < 12)
        {
            properties.lightModel                      = LightingModel::AtmosphereModel;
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
