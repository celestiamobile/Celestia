// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#include <OpenGL/OpenGL.h>
#include <algorithm>
#include <array>
#include <celengine/atmosphere.h>
#include <celengine/autoexposure.h>
#include <celengine/framebuffer.h>
#include <celengine/fisheyeprojectionmode.h>
#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/galaxylight.h>
#include <celengine/glsupport.h>
#include <celengine/lightenv.h>
#include <celengine/pointstarvertexbuffer.h>
#include <celengine/perspectiveprojectionmode.h>
#include <celengine/psfstarvertexbuffer.h>
#include <celengine/radiometry.h>
#include <celengine/rendcontext.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <celrender/legacylargestarrenderer.h>
#include <celrender/psfglowlargerenderer.h>
#include <celutil/logger.h>
#include <cmath>
#include <doctest.h>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

namespace
{

class Context
{
public:
    explicit Context(bool linear = false)
    {
        celestia::util::CreateLogger();
        CGLPixelFormatAttribute attributes[]{
            kCGLPFAOpenGLProfile, static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core),
            kCGLPFAAllowOfflineRenderers, static_cast<CGLPixelFormatAttribute>(0),
        };
        CGLPixelFormatObj format{};
        GLint count{};
        REQUIRE(CGLChoosePixelFormat(attributes, &format, &count) == kCGLNoError);
        REQUIRE(format != nullptr);
        auto result = CGLCreateContext(format, nullptr, &context);
        CGLDestroyPixelFormat(format);
        REQUIRE(result == kCGLNoError);
        REQUIRE(CGLSetCurrentContext(context) == kCGLNoError);
        REQUIRE(celestia::gl::init());
        previousLinear = celestia::gl::sRGBRendering;
        celestia::gl::sRGBRendering = linear;
    }

    ~Context()
    {
        celestia::gl::sRGBRendering = previousLinear;
        CGLSetCurrentContext(nullptr);
        CGLDestroyContext(context);
    }

private:
    CGLContextObj context{};
    bool previousLinear{};
};

struct MeterFixture
{
    explicit MeterFixture(bool linear = false) : context(linear) {}

    Context context;
    Renderer renderer;

    void clear(FramebufferObject& source)
    {
        REQUIRE(source.bind());
        renderer.removeScissor();
        renderer.setPipelineState({});
        const float black[]{ 0, 0, 0, 0 };
        glClearBufferfv(GL_COLOR, 1, black);
    }

    void light(int x, int y, int width, int height, float luminance)
    {
        renderer.setScissor(x, y, width, height);
        const float color[]{ luminance, luminance, luminance, 1 };
        glClearBufferfv(GL_COLOR, 1, color);
        renderer.removeScissor();
    }

    void measure(AutoExposure& meter, const FramebufferObject& source, double now = 0)
    {
        REQUIRE(meter.meter(renderer, source, now));
        glFinish();
        REQUIRE(meter.advance(now));
        glFinish();
        REQUIRE(meter.advance(now));
        REQUIRE(glGetError() == GL_NO_ERROR);
    }
};

constexpr auto Attachments =
    FramebufferObject::Attachment::Color | FramebufferObject::Attachment::Meter;

struct PsfFixture : MeterFixture
{
    PsfFixture() : MeterFixture(true) {}

    ~PsfFixture()
    {
        celestia::gl::maxPointSize = savedMaxPointSize;
    }

    std::array<double, 2> draw(
        FramebufferObject     &target,
        const Eigen::Vector3f &position,
        bool                   glow,
        bool                   billboard,
        int                    samples,
        float                  depth = 1.0f)
    {
        REQUIRE(target.bind());
        renderer.setViewport(0, 0, target.width(), target.height());
        Renderer::PipelineState state;
        state.depthMask = true;
        renderer.setPipelineState(state);
        const float black[]{ 0, 0, 0, 0 };
        glClearBufferfv(GL_DEPTH, 0, &depth);
        glClearBufferfv(GL_COLOR, 0, black);
        glClearBufferfv(GL_COLOR, 1, black);
        state.depthMask   = false;
        state.depthTest   = true;
        state.multisample = samples > 1;
        renderer.setPipelineState(state);
        glDepthFunc(GL_LEQUAL);
        if (glow && billboard)
        {
            celestia::render::PsfGlowLargeRenderer buffer(renderer, 1);
            buffer.start();
            buffer.addStar(position, Color::White, 1.0f, 0.0f, 1.0f);
            buffer.finish();
        }
        else
        {
            celestia::gl::maxPointSize = billboard ? 1 : savedMaxPointSize;
            celestia::render::PsfStarVertexBuffer buffer(renderer, 1);
            buffer.start(
                glow ? celestia::render::PsfStarVertexBuffer::Mode::Glow :
                       celestia::render::PsfStarVertexBuffer::Mode::Point);
            buffer.addStar(position, Color::White, Eigen::Vector2f(1, .25f), 0, 1);
            buffer.finish();
        }
        REQUIRE(target.resolve(Attachments));
        GLuint readFbo;
        glGenFramebuffers(1, &readFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        std::array<double, 2> flux{};
        for (int attachment : { 0, 1 })
        {
            glFramebufferTexture2D(
                GL_READ_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                GL_TEXTURE_2D,
                attachment == 0 ? target.colorTexture() : target.meterTexture(),
                0);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<float> pixels(target.width() * target.height() * 4);
            glReadPixels(0, 0, target.width(), target.height(), GL_RGBA, GL_FLOAT, pixels.data());
            for (std::size_t i = 1; i < pixels.size(); i += 4) flux[attachment] += pixels[i];
        }
        glDeleteFramebuffers(1, &readFbo);
        REQUIRE(glGetError() == GL_NO_ERROR);
        return flux;
    }

    GLint savedMaxPointSize{ celestia::gl::maxPointSize };
};

struct DustRayFixture : MeterFixture
{
    struct Pixel
    {
        std::array<float, 4> display{};
        std::array<float, 4> meter{};
    };

    DustRayFixture() :
        MeterFixture(true),
        target(32, 32, Attachments | FramebufferObject::Attachment::Depth, 1, true),
        triangle(celestia::gl::VertexObject::Primitive::Triangles)
    {
        REQUIRE(target.isValid());
        renderer.setViewport(0, 0, 32, 32);
        constexpr std::array vertices{ -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
        buffer = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array,
            std::as_bytes(std::span{ vertices }), celestia::gl::Buffer::BufferUsage::StaticDraw);
        triangle.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 2,
            celestia::gl::VertexObject::DataType::Float, false, 2 * sizeof(float), 0).setCount(3);
        auto& manager = renderer.getShaderManager();
        manager.setCameraExposure(1);
        shader = manager.getShader(StaticShader::Comet);
        REQUIRE(shader != nullptr);
        shader->use();
        shader->intParam("calibratedDust") = 1;
        shader->vec3Param("tailAxis") = Eigen::Vector3f(0, 1, 0);
        shader->floatParam("columnScale") = 1;
        shader->floatParam("dustAsymmetry") = 0;
        shader->intParam("dustLightCount") = 1;
        shader->vec3Param("dustLightColor[0]") = Eigen::Vector3f::Ones();
        setRay(Eigen::Vector3f(0, .5f, -10), Eigen::Vector3f(0, .5f, 0),
               Eigen::Vector3f(0, 0, -1));
    }

    void setRay(const Eigen::Vector3f& camera, const Eigen::Vector3f& boundary,
                const Eigen::Vector3f& normal)
    {
        shader->use();
        Eigen::Matrix4f projection = Eigen::Matrix4f::Identity();
        projection(2, 2) = 1e-12f;
        shader->setMVPMatrices(projection);
        shader->vec3Param("cameraTail") = camera;
        shader->vec3Param("tailOrigin") = -boundary * 1e10f;
        shader->floatParam("tailLength") = 1e10f;
        glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, normal.x(), normal.y(), normal.z());
    }

    Pixel pixel(bool occluded = false)
    {
        REQUIRE(target.bind());
        Renderer::PipelineState state;
        state.depthMask = true;
        renderer.setPipelineState(state);
        const float depth = occluded ? .25f : 1;
        glClearBufferfv(GL_DEPTH, 0, &depth);
        state.depthMask = false;
        state.depthTest = true;
        renderer.setPipelineState(state);
        const float black[]{ 0, 0, 0, 0 };
        glClearBufferfv(GL_COLOR, 0, black);
        glClearBufferfv(GL_COLOR, 1, black);
        shader->use();
        triangle.draw();
        Pixel result;
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, result.display.data());
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, result.meter.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        return result;
    }

    float radiance(bool occluded = false)
    {
        return pixel(occluded).display[0];
    }

    FramebufferObject target;
    celestia::gl::Buffer::SharedPtr buffer;
    celestia::gl::VertexObject triangle;
    CelestiaGLProgram* shader{};
};

} // namespace

TEST_SUITE_BEGIN("Automatic exposure GPU");

TEST_CASE("PSF sprites survive rounded depth partition boundaries without bypassing occlusion")
{
    PsfFixture            fixture;
    constexpr int         size     = 32;
    const Eigen::Matrix4f identity = Eigen::Matrix4f::Identity();
    fixture.renderer.setCurrentProjectionMatrix(identity);
    fixture.renderer.setCurrentModelViewMatrix(identity);
    for (int samples : { 1, 4 })
        for (bool glow : { false, true })
            for (bool billboard : { false, true })
            {
                CAPTURE(samples);
                CAPTURE(glow);
                CAPTURE(billboard);
                FramebufferObject target(
                    size,
                    size,
                    Attachments | FramebufferObject::Attachment::Depth,
                    samples,
                    true);
                REQUIRE(target.isValid());
                std::array<double, 2> reference{};
                for (float z : { 0.0f, std::nextafter(1.0f, 2.0f), std::nextafter(-1.0f, -2.0f) })
                    for (bool occluded : { false, true })
                    {
                        if (occluded && z < 0)
                            continue;
                        CAPTURE(z);
                        CAPTURE(occluded);
                        const float depth = occluded ? .25f : 1.0f;
                        const auto  flux  = fixture.draw(
                            target,
                            Eigen::Vector3f(0, 0, z),
                            glow,
                            billboard,
                            samples,
                            depth);
                        for (int attachment : { 0, 1 })
                        {
                            if (z == 0 && !occluded)
                            {
                                reference[attachment] = flux[attachment];
                                if (attachment == 0 || !glow)
                                    CHECK(flux[attachment] > 0);
                            }
                            CHECK(
                                flux[attachment]
                                == doctest::Approx(occluded ? 0 : reference[attachment]));
                        }
                    }
            }
}

TEST_CASE("PSF fisheye sprites reject behind-camera anchors while retaining boundary correction")
{
    PsfFixture                              fixture;
    constexpr int                           width = 64, height = 32;
    celestia::engine::FisheyeProjectionMode fisheye(width, height, 96);
    fixture.renderer.getShaderManager().setFisheyeEnabled(true);
    struct Scene
    {
        std::string_view name;
        float            x;
        float            z;
        float            farPlane;
        bool             visible;
    };
    const std::array scenes{
        Scene{ "front", 400, -100, 1e9f, true },
        Scene{ "behind", 400, 100, 1e9f, false },
        Scene{ "behind rounded onto near plane", 2, .5f, 1e9f, false },
        Scene{ "eye plane", 2, 0, 1e9f, false },
        Scene{ "rounded near boundary", 2, std::nextafter(-.5f, 0.0f), 1, true },
        Scene{ "rounded far boundary", 2, std::nextafter(-1.0f, -2.0f), 1, true },
    };
    for (int samples : { 1, 4 })
        for (bool glow : { false, true })
            for (bool billboard : { false, true })
            {
                CAPTURE(samples);
                CAPTURE(glow);
                CAPTURE(billboard);
                FramebufferObject target(
                    width,
                    height,
                    Attachments | FramebufferObject::Attachment::Depth,
                    samples,
                    true);
                REQUIRE(target.isValid());
                for (bool rotated : { false, true })
                {
                    CAPTURE(rotated);
                    Eigen::Matrix4f modelView = Eigen::Matrix4f::Identity();
                    if (rotated)
                        modelView(0, 0) = modelView(2, 2) = -1;
                    fixture.renderer.setCurrentModelViewMatrix(modelView);
                    for (const auto &scene : scenes)
                    {
                        CAPTURE(scene.name);
                        const Eigen::Matrix4f projection
                            = fisheye.getProjectionMatrix(.5f, scene.farPlane, 1);
                        fixture.renderer.setCurrentProjectionMatrix(projection);
                        const float sign = rotated ? -1.0f : 1.0f;
                        const auto  flux = fixture.draw(
                            target,
                            Eigen::Vector3f(sign * scene.x, 0, sign * scene.z),
                            glow,
                            billboard,
                            samples);
                        for (int attachment : { 0, 1 })
                        {
                            if (scene.visible && (attachment == 0 || !glow))
                                CHECK(flux[attachment] > 0);
                            else
                                CHECK(flux[attachment] == 0);
                        }
                    }
                }
            }
}

TEST_CASE("PSF sprite occlusion preserves near, interior and far projection depths")
{
    constexpr int width = 64, height = 32;
    for (bool fisheye : { false, true })
    {
        CAPTURE(fisheye);
        PsfFixture                                  fixture;
        celestia::engine::FisheyeProjectionMode     fisheyeProjection(width, height, 96);
        celestia::engine::PerspectiveProjectionMode perspectiveProjection(width, height, 500, 96);
        const Eigen::Matrix4f projection = fisheye ?
                                               fisheyeProjection.getProjectionMatrix(.5f, 1, 1) :
                                               perspectiveProjection.getProjectionMatrix(.5f, 1, 1);
        const Eigen::Matrix4f modelView  = Eigen::Matrix4f::Identity();
        fixture.renderer.getShaderManager().setFisheyeEnabled(fisheye);
        fixture.renderer.setCurrentProjectionMatrix(projection);
        fixture.renderer.setCurrentModelViewMatrix(modelView);
        for (int samples : { 1, 4 })
            for (bool glow : { false, true })
                for (bool billboard : { false, true })
                {
                    CAPTURE(samples);
                    CAPTURE(glow);
                    CAPTURE(billboard);
                    FramebufferObject target(
                        width,
                        height,
                        Attachments | FramebufferObject::Attachment::Depth,
                        samples,
                        true);
                    REQUIRE(target.isValid());
                    for (float z :
                         { std::nextafter(-.5f, 0.0f), -.7f, std::nextafter(-1.0f, -2.0f) })
                    {
                        CAPTURE(z);
                        const Eigen::Vector4f clip = projection * Eigen::Vector4f(0, 0, z, 1);
                        const float           expectedDepth
                            = std::clamp(.5f * (clip.z() / clip.w() + 1), 0.0f, 1.0f);
                        for (float blockerDepth : { std::max(0.0f, expectedDepth - .05f),
                                                    std::min(1.0f, expectedDepth + .05f) })
                        {
                            CAPTURE(blockerDepth);
                            const auto flux = fixture.draw(
                                target,
                                Eigen::Vector3f(0, 0, z),
                                glow,
                                billboard,
                                samples,
                                blockerDepth);
                            for (int attachment : { 0, 1 })
                            {
                                if (expectedDepth <= blockerDepth && (attachment == 0 || !glow))
                                    CHECK(flux[attachment] > 0);
                                else
                                    CHECK(flux[attachment] == 0);
                            }
                        }
                    }
                }
    }
}

TEST_CASE("Physical-light metering and ring stencil attachments remain independent with MSAA")
{
    Context context;
    for (int samples : { 1, 4 })
    {
        for (bool stencil : { false, true })
        {
            for (bool meter : { false, true })
            {
                CAPTURE(samples);
                CAPTURE(stencil);
                CAPTURE(meter);
                auto attachments
                    = FramebufferObject::Attachment::Color | FramebufferObject::Attachment::Depth;
                if (stencil)
                    attachments |= FramebufferObject::Attachment::Stencil;
                if (meter)
                    attachments |= FramebufferObject::Attachment::Meter;
                FramebufferObject target(4, 4, attachments, samples, true);
                REQUIRE(target.isValid());
                REQUIRE(target.bind());
                CHECK((target.meterTexture() != 0) == meter);

                GLint stencilType = GL_NONE;
                glGetFramebufferAttachmentParameteriv(
                    GL_DRAW_FRAMEBUFFER,
                    GL_STENCIL_ATTACHMENT,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                    &stencilType);
                CHECK((stencilType != GL_NONE) == stencil);

                constexpr std::array<float, 4> display{ .25f, .5f, .75f, 1 };
                constexpr std::array<float, 4> physical{ .125f, .25f, .5f, 1 };
                glClearBufferfv(GL_COLOR, 0, display.data());
                if (meter)
                    glClearBufferfv(GL_COLOR, 1, physical.data());
                REQUIRE(target.resolve(Attachments));

                std::array<float, 4 * 4 * 4> pixels;
                glBindTexture(GL_TEXTURE_2D, target.colorTexture());
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
                for (std::size_t channel = 0; channel < display.size(); ++channel)
                    CHECK(pixels[channel] == display[channel]);
                if (meter)
                {
                    glBindTexture(GL_TEXTURE_2D, target.meterTexture());
                    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
                    for (std::size_t channel = 0; channel < physical.size(); ++channel)
                        CHECK(pixels[channel] == physical[channel]);
                }
                REQUIRE(glGetError() == GL_NO_ERROR);
            }
        }
    }
}

TEST_CASE("Galaxy volumes integrate emission and extinction with independent physical exposure")
{
    MeterFixture      fixture(true);
    constexpr int     size = 32;
    FramebufferObject target(size, size, Attachments, 1, true);
    REQUIRE(target.isValid());
    fixture.renderer.setViewport(0, 0, size, size);
    GLuint texture{};
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, texture);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    std::array<float, 4 * 4 * 4 * 4> volume{};
    for (std::size_t index = 0; index < volume.size(); index += 4)
    {
        volume[index]     = .8f;
        volume[index + 1] = 1;
        volume[index + 2] = 1.3f;
        volume[index + 3] = .5f;
    }
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, 4, 4, 4, 0, GL_RGBA, GL_FLOAT, volume.data());
    constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
    auto                 buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }));
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleStrip);
    quad.addVertexBuffer(
            buffer,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            2,
            celestia::gl::VertexObject::DataType::Float,
            false)
        .setCount(4);
    auto &manager = fixture.renderer.getShaderManager();
    auto *shader  = manager.getShader(StaticShader::GalaxyVolume);
    REQUIRE(shader != nullptr);
    shader->use();
    shader->vec4Param("screenRect")        = Eigen::Vector4f(-1, -1, 1, 1);
    shader->samplerParam("galaxyVolume")   = 0;
    shader->samplerParam("galaxySurface")  = 1;
    shader->mat3Param("eyeToGalaxy")       = Eigen::Matrix3f::Identity();
    shader->vec3Param("volumeBounds")      = Eigen::Vector3f::Ones();
    shader->vec3Param("volumeSize")        = Eigen::Vector3f::Constant(4);
    shader->vec4Param("viewport")          = Eigen::Vector4f(0, 0, size, size);
    shader->vec2Param("projectionOffset")  = Eigen::Vector2f::Zero();
    shader->floatParam("logicalPixelArea") = 1;
    shader->floatParam("volumeWeight")     = 1;
    shader->intParam("samplingGrid")       = 1;
    shader->vec2Param("rayCenter")         = Eigen::Vector2f::Zero();
    shader->vec3Param("ellipticalSigma")   = Eigen::Map<const Eigen::Vector3f>(
        celestia::engine::GalaxyLightModel::EllipticalSigma.data());
    shader->vec3Param("ellipticalCoefficients")
        = celestia::engine::GalaxyLightModel::ellipticalCoefficients();
    shader->vec3Param("ellipticalColor") = Eigen::Vector3f::Ones();
    celestia::engine::GalacticForm     form;
    celestia::engine::GalaxyLightModel elliptical(form, GalaxyType::E0);
    celestia::engine::GalaxyLightModel disk(form, GalaxyType::Sb);
    GLuint                             surfaceTexture{};
    glGenTextures(1, &surfaceTexture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, surfaceTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA16F,
        disk.size().x(),
        disk.size().z(),
        0,
        GL_RGBA,
        GL_FLOAT,
        disk.data().data());
    glActiveTexture(GL_TEXTURE0);
    shader->vec3Param("diskScaleHeights")      = disk.diskScaleHeights();
    shader->vec2Param("diskBulgeCoefficients") = disk.diskBulgeCoefficients();

    for (int model : { 0, 1, 2 })
        for (float exposure : { .5f, 4.0f, 1e20f })
            for (float gain : { 1.0f, 5.0f })
                for (float distance : { 0.0f, 3.0f, 1e8f })
                    for (bool fisheye : { false, true })
                        for (int steps : { 16, 128 })
                        {
                            if (fisheye && distance > 1e7f)
                                continue;
                            bool analytic  = model == 1;
                            bool separable = model == 2;
                            CAPTURE(exposure);
                            CAPTURE(analytic);
                            CAPTURE(separable);
                            CAPTURE(gain);
                            CAPTURE(distance);
                            CAPTURE(fisheye);
                            CAPTURE(steps);
                            float projection = distance > 1e7f ? 1e8f : 1;
                            manager.setCameraExposure(exposure);
                            manager.setPhysicalLightScale(.25f / exposure);
                            REQUIRE(target.bind());
                            fixture.renderer.setPipelineState({});
                            shader->use();
                            shader->vec3Param("cameraGalaxy")   = Eigen::Vector3f(0, 0, distance);
                            shader->intParam("planeOrigin")     = distance > 1e7f ? 1 : 0;
                            shader->floatParam("planeDistance") = distance;
                            shader->vec2Param("projectionScale")
                                = Eigen::Vector2f::Constant(projection);
                            shader->intParam("fisheye")            = fisheye ? 1 : 0;
                            shader->intParam("maxSteps")           = steps;
                            shader->intParam("analyticElliptical") = analytic ? 1 : 0;
                            shader->intParam("separableDisk")      = separable ? 1 : 0;
                            shader->vec3Param("volumeBounds")
                                = separable ? disk.bounds() : Eigen::Vector3f::Ones().eval();
                            shader->vec3Param("volumeSize")
                                = separable ?
                                      Eigen::Vector3f(disk.size().x(), 96, disk.size().z()) :
                                      Eigen::Vector3f::Constant(4).eval();
                            shader->floatParam("radianceScale") = projection * projection;
                            shader->floatParam("visualGain")    = gain;
                            quad.draw();
                            double plane = std::sqrt(2.0) / (size * projection);
                            double angle
                                = fisheye ? plane * std::numbers::pi / 2 : std::atan(plane);
                            double length     = (distance == 0 ? 1 : 2) / std::cos(angle);
                            double solidAngle = 4.0 / (size * size)
                                                * (fisheye ? std::numbers::pi * std::numbers::pi / 4
                                                                 * std::sin(angle) / angle :
                                                             std::pow(1 + plane * plane, -1.5));
                            double expected = -std::expm1(-.5 * length) / .5 * solidAngle;
                            if (analytic || separable)
                            {
                                Eigen::Vector3f direction(
                                    static_cast<float>(std::sin(angle) / std::sqrt(2.0)),
                                    static_cast<float>(std::sin(angle) / std::sqrt(2.0)),
                                    static_cast<float>(-std::cos(angle)));
                                Eigen::Vector3f origin(0, 0, distance);
                                if (distance > 1e7f)
                                    origin = Eigen::Vector3f(1.0f / size, 1.0f / size, 2);
                                expected = (separable ? disk.integrate(origin, direction, steps) :
                                                        elliptical.integrate(origin, direction))
                                               .y()
                                           * solidAngle;
                            }
                            for (int attachment : { 0, 1 })
                            {
                                std::array<float, 4> pixel{};
                                glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
                                glReadPixels(
                                    size / 2,
                                    size / 2,
                                    1,
                                    1,
                                    GL_RGBA,
                                    GL_FLOAT,
                                    pixel.data());
                                CHECK(std::isfinite(pixel[1]));
                                CHECK(pixel[1] <= 65504);
                                if (attachment == 0 && exposure > 1e10f)
                                    CHECK(pixel[1] == 65504);
                                else
                                    CHECK(
                                        pixel[1]
                                        == doctest::Approx(
                                               expected * (attachment == 0 ? exposure * gain : .25))
                                               .epsilon(.002)
                                               .scale(0));
                            }
                            REQUIRE(glGetError() == GL_NO_ERROR);
                        }
    manager.setCameraExposure(1);
    manager.setPhysicalLightScale(1);
    shader->use();
    shader->intParam("planeOrigin")      = 0;
    shader->intParam("fisheye")          = 0;
    shader->floatParam("visualGain")     = 1;
    shader->floatParam("radianceScale")  = 1e4f;
    shader->vec2Param("projectionScale") = Eigen::Vector2f::Ones();
    for (float height : { .349f, .351f, .5f })
    {
        CAPTURE(height);
        Eigen::Vector3f origin(0, height, 3);
        Eigen::Vector3f direction = Eigen::Vector3f(1.0f / size, 1.0f / size, -1).normalized();
        shader->vec3Param("cameraGalaxy") = origin;
        quad.draw();
        double solidAngle = 4.0 / (size * size) * std::pow(1 + 2.0 / (size * size), -1.5);
        double expected   = disk.integrate(origin, direction).y() * solidAngle * 1e4;
        for (int attachment : { 0, 1 })
        {
            std::array<float, 4> pixel{};
            glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
            glReadPixels(size / 2, size / 2, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
            CHECK(pixel[1] > 0);
            CHECK(pixel[1] == doctest::Approx(expected).epsilon(.002));
        }
        REQUIRE(glGetError() == GL_NO_ERROR);
    }
    shader->floatParam("stellarCompletenessDistance") = .1f;
    for (float height : { 0.0f, .02f })
    {
        CAPTURE(height);
        Eigen::Vector3f origin(.55f, height, 0);
        Eigen::Vector3f direction = Eigen::Vector3f(1.0f / size, 1.0f / size, -1).normalized();
        shader->vec3Param("cameraGalaxy") = origin;
        quad.draw();
        double solidAngle = 4.0 / (size * size) * std::pow(1 + 2.0 / (size * size), -1.5);
        double expected   = disk.integrate(origin, direction, 128, .1f).y() * solidAngle * 1e4;
        std::array<float, 4> pixel{};
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(size / 2, size / 2, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
        CHECK(pixel[1] > 0);
        CHECK(pixel[1] == doctest::Approx(expected).epsilon(.002));
        REQUIRE(glGetError() == GL_NO_ERROR);
    }
    glDeleteTextures(1, &texture);
    glDeleteTextures(1, &surfaceTexture);
}

TEST_CASE("Small elliptical galaxies retain their cores through the point-volume transition")
{
    MeterFixture      fixture(true);
    constexpr int     size = 128;
    FramebufferObject target(size, size, Attachments, 1, true);
    REQUIRE(target.isValid());
    fixture.renderer.setViewport(0, 0, size, size);
    constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
    auto                 buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }));
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleStrip);
    quad.addVertexBuffer(
            buffer,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            2,
            celestia::gl::VertexObject::DataType::Float,
            false)
        .setCount(4);
    auto &manager = fixture.renderer.getShaderManager();
    manager.setCameraExposure(1);
    manager.setPhysicalLightScale(1);
    auto *shader = manager.getShader(StaticShader::GalaxyVolume);
    REQUIRE(shader != nullptr);
    shader->use();
    shader->samplerParam("galaxySurface")  = 1;
    shader->vec4Param("screenRect")        = Eigen::Vector4f(-1, -1, 1, 1);
    shader->vec3Param("volumeBounds")      = Eigen::Vector3f::Ones();
    shader->vec4Param("viewport")          = Eigen::Vector4f(0, 0, size, size);
    shader->vec2Param("projectionOffset")  = Eigen::Vector2f::Zero();
    shader->floatParam("logicalPixelArea") = 1;
    shader->intParam("planeOrigin")        = 1;
    shader->floatParam("planeDistance")    = 100;
    shader->intParam("analyticElliptical") = 1;
    shader->vec3Param("ellipticalSigma")   = Eigen::Map<const Eigen::Vector3f>(
        celestia::engine::GalaxyLightModel::EllipticalSigma.data());
    shader->vec3Param("ellipticalCoefficients")
        = celestia::engine::GalaxyLightModel::ellipticalCoefficients();
    shader->vec3Param("ellipticalColor") = Eigen::Vector3f::Ones();
    shader->floatParam("visualGain")     = 1;
    shader->floatParam("pointSigma")     = 1.2f;
    shader->vec3Param("pointFlux")       = Eigen::Vector3f::Ones();
    for (float axis : { 1.0f, .125f })
        for (float radiusPixels : { 4.5f, 6.0f, 8.0f, 16.0f })
            for (float phase : { 0.0f, .37f })
            {
                CAPTURE(axis);
                CAPTURE(radiusPixels);
                CAPTURE(phase);
                float weight = std::clamp((radiusPixels - 4) / 4, 0.0f, 1.0f);
                weight       = weight * weight * (3 - 2 * weight);
                REQUIRE(target.bind());
                fixture.renderer.setPipelineState({});
                const float black[]{ 0, 0, 0, 0 };
                glClearBufferfv(GL_COLOR, 0, black);
                glClearBufferfv(GL_COLOR, 1, black);
                shader->use();
                float extent                    = std::max(radiusPixels, 4 * 1.2f) + 1;
                shader->vec4Param("screenRect") = Eigen::Vector4f(
                    2 * (phase - extent) / size,
                    2 * (phase - extent) / size,
                    2 * (phase + extent) / size,
                    2 * (phase + extent) / size);
                shader->mat3Param("eyeToGalaxy")
                    = Eigen::Vector3f(1 / axis, 1 / axis, 1).asDiagonal();
                shader->vec2Param("projectionScale")
                    = Eigen::Vector2f::Constant(200 * radiusPixels / size);
                shader->floatParam("radianceScale") = 10000 / (axis * axis);
                shader->floatParam("volumeWeight")  = weight;
                shader->vec2Param("rayCenter")      = Eigen::Vector2f::Constant(2 * phase / size);
                shader->vec2Param("pointCenter")    = Eigen::Vector2f::Constant(size * .5f + phase);
                shader->intParam("samplingGrid")    = static_cast<int>(
                    std::clamp(std::ceil(.65f / (.045f * axis * radiusPixels)), 1.0f, 16.0f));
                quad.draw();
                std::vector<float> pixels(size * size * 4);
                glReadBuffer(GL_COLOR_ATTACHMENT1);
                glReadPixels(0, 0, size, size, GL_RGBA, GL_FLOAT, pixels.data());
                double flux = 0;
                for (std::size_t index = 1; index < pixels.size(); index += 4)
                    flux += pixels[index];
                CHECK(flux == doctest::Approx(1).epsilon(.003));
                REQUIRE(glGetError() == GL_NO_ERROR);
            }
}

TEST_CASE("Unresolved galaxies conserve pixel-integrated flux at subpixel positions and low DPI")
{
    MeterFixture      fixture(true);
    constexpr int     size = 32;
    FramebufferObject target(size, size, Attachments, 1, true);
    REQUIRE(target.isValid());
    fixture.renderer.setViewport(0, 0, size, size);
    constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
    auto                 buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }));
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleStrip);
    quad.addVertexBuffer(
            buffer,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            2,
            celestia::gl::VertexObject::DataType::Float,
            false)
        .setCount(4);
    auto &manager = fixture.renderer.getShaderManager();
    auto *shader  = manager.getShader(StaticShader::GalaxyVolume);
    REQUIRE(shader != nullptr);
    auto instances = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array);
    shader->use();
    shader->samplerParam("galaxySurface") = 1;
    constexpr int stride                  = 9 * sizeof(float);
    quad.addInstanceBuffer(
        instances,
        1,
        4,
        celestia::gl::VertexObject::DataType::Float,
        false,
        stride,
        0);
    quad.addInstanceBuffer(
        instances,
        2,
        2,
        celestia::gl::VertexObject::DataType::Float,
        false,
        stride,
        4 * sizeof(float));
    quad.addInstanceBuffer(
        instances,
        3,
        3,
        celestia::gl::VertexObject::DataType::Float,
        false,
        stride,
        6 * sizeof(float));
    for (bool batch : { false, true })
        for (float phase : { 0.0f, .37f })
            for (float dpi : { .5f, 1.0f, 2.0f })
                for (float exposure : { .5f, 4.0f, 1e20f })
                {
                    CAPTURE(phase);
                    CAPTURE(dpi);
                    CAPTURE(exposure);
                    CAPTURE(batch);
                    manager.setCameraExposure(exposure);
                    manager.setPhysicalLightScale(.25f / exposure);
                    REQUIRE(target.bind());
                    Renderer::PipelineState state;
                    state.blending  = true;
                    state.blendFunc = { GL_ONE, GL_ONE };
                    fixture.renderer.setPipelineState(state);
                    const float black[]{ 0, 0, 0, 0 };
                    glClearBufferfv(GL_COLOR, 0, black);
                    glClearBufferfv(GL_COLOR, 1, black);
                    std::array<float, 18> data;
                    for (int index : { 0, 9 })
                    {
                        data[index] = data[index + 1] = -1;
                        data[index + 2] = data[index + 3] = 1;
                        data[index + 4] = data[index + 5] = size * .5f + phase;
                        data[index + 6] = data[index + 7] = data[index + 8] = 2.5f * dpi * dpi;
                    }
                    instances->setData(std::as_bytes(std::span{ data }));
                    shader->use();
                    shader->intParam("pointBatch")     = batch ? 1 : 0;
                    shader->vec4Param("screenRect")    = Eigen::Vector4f(-1, -1, 1, 1);
                    shader->floatParam("volumeWeight") = 0;
                    shader->floatParam("visualGain")   = 1;
                    shader->floatParam("pointSigma")   = 1.2f * std::max(1.0f, dpi);
                    shader->vec2Param("pointCenter")
                        = Eigen::Vector2f::Constant(size * .5f + phase);
                    shader->vec3Param("pointFlux") = Eigen::Vector3f::Constant(5 * dpi * dpi);
                    if (batch)
                        quad.drawInstances(2);
                    else
                        quad.draw();
                    for (int attachment : { 0, 1 })
                    {
                        std::vector<float> pixels(size * size * 4);
                        glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
                        glReadPixels(0, 0, size, size, GL_RGBA, GL_FLOAT, pixels.data());
                        double flux = 0;
                        for (std::size_t index = 1; index < pixels.size(); index += 4)
                            flux += pixels[index];
                        if (attachment != 0 || exposure < 1e10f)
                            CHECK(
                                flux
                                == doctest::Approx(
                                       5 * dpi * dpi * (attachment == 0 ? exposure : .25f))
                                       .epsilon(.002)
                                       .scale(0));
                        REQUIRE(glGetError() == GL_NO_ERROR);
                    }
                }
}

TEST_CASE("Globular glow and stars conserve flux with independent physical exposure")
{
    MeterFixture fixture(true);
    constexpr int size = 128;
    FramebufferObject target(size, size, Attachments, 1, true);
    REQUIRE(target.isValid());
    fixture.renderer.setViewport(0, 0, size, size);
    GLuint textures[2]{};
    glGenTextures(2, textures);
    const unsigned char color[]{ 204, 102, 51 };
    std::array<float, 64> profile{};
    for (int y : { 3, 4 })
        for (int x : { 3, 4 })
            profile[y * 8 + x] = 4;
    for (int unit = 0; unit < 2; ++unit)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, textures[unit]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (unit == 0)
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, color);
        else
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, 8, 8, 0, GL_RED, GL_FLOAT, profile.data());
            glGenerateMipmap(GL_TEXTURE_2D);
        }
    }
    constexpr std::array vertices{
        -1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 0.0f, 1.0f, 0.0f,
    };
    auto buffer = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }), celestia::gl::Buffer::BufferUsage::StaticDraw);
    celestia::gl::VertexObject quad(celestia::gl::VertexObject::Primitive::TriangleFan);
    quad.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
        celestia::gl::VertexObject::DataType::Float, false, 6 * sizeof(float), 0);
    quad.addVertexBuffer(buffer, CelestiaGLProgram::TextureCoord0AttributeIndex, 3,
        celestia::gl::VertexObject::DataType::Float, false, 6 * sizeof(float), 3 * sizeof(float));
    constexpr std::array position{ 0.0f, 0.0f, 0.0f };
    auto pointBuffer = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ position }), celestia::gl::Buffer::BufferUsage::StaticDraw);
    celestia::gl::VertexObject point(celestia::gl::VertexObject::Primitive::Points);
    point.addVertexBuffer(pointBuffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
        celestia::gl::VertexObject::DataType::Float, false, 3 * sizeof(float), 0);
    auto& manager = fixture.renderer.getShaderManager();
    auto* core = manager.getShader(StaticShader::Tidal);
    auto* stars = manager.getShader(StaticShader::Globular);
    REQUIRE(core != nullptr);
    REQUIRE(stars != nullptr);
    glEnable(GL_PROGRAM_POINT_SIZE);
    for (float exposure : { .5f, 4.0f, 1e20f })
    for (float blend : { 0.0f, .5f, 1.0f })
    for (float phase : { 0.0f, .37f })
    for (int dpi : { 48, 72, 96, 192 })
    for (float projectedSize : { 0.0f, 32.0f })
    {
        CAPTURE(exposure);
        CAPTURE(blend);
        CAPTURE(phase);
        CAPTURE(dpi);
        CAPTURE(projectedSize);
        float dpiScale = dpi / 96.0f;
        float pixelArea = dpiScale * dpiScale;
        float coreSize = celestia::engine::detail::globularCorePixelSize(projectedSize, dpiScale);
        manager.setCameraExposure(exposure);
        manager.setPhysicalLightScale(.25f / exposure);
        REQUIRE(target.bind());
        Renderer::PipelineState state;
        state.blending = true;
        state.blendFunc = { GL_ONE, GL_ONE };
        fixture.renderer.setPipelineState(state);
        const float black[]{ 0, 0, 0, 0 };
        glClearBufferfv(GL_COLOR, 0, black);
        glClearBufferfv(GL_COLOR, 1, black);
        core->use();
        Eigen::Matrix4f projection = Eigen::Matrix4f::Identity();
        projection(0, 3) = 2 * phase / size;
        core->setMVPMatrices(projection);
        core->intParam("calibratedGlobular") = 1;
        core->samplerParam("colorTex") = 0;
        core->samplerParam("tidalTex") = 1;
        core->floatParam("coreSize") = coreSize;
        core->floatParam("coreRadiance") = 4 * 5 * blend * pixelArea / (coreSize * coreSize);
        core->floatParam("profileLOD") = .4f;
        core->vec2Param("viewportRcp") = Eigen::Vector2f::Constant(1.0f / size);
        quad.draw(4);
        stars->use();
        stars->setMVPMatrices(projection);
        stars->intParam("calibratedGlobular") = 1;
        stars->samplerParam("colorTex") = 0;
        stars->samplerParam("starTex") = 1;
        stars->mat3Param("m") = Eigen::Matrix3f::Identity();
        stars->vec3Param("offset") = Eigen::Vector3f(0, 0, -10);
        stars->floatParam("pixelWeight") = blend;
        stars->floatParam("pointSize") = 6;
        stars->intParam("profileLevel") = 1;
        stars->floatParam("luminosityPerWeight") = 1000;
        stars->floatParam("pointNormalization") = 4.0f * pixelArea / 36;
        glVertexAttrib3f(CelestiaGLProgram::TextureCoord0AttributeIndex, 1, .5f, 0);
        point.draw(1);
        for (int attachment : { 0, 1 })
        {
            std::vector<float> pixels(size * size * 4);
            glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
            glReadPixels(0, 0, size, size, GL_RGBA, GL_FLOAT, pixels.data());
            double flux = 0;
            bool finite = true;
            float peak = 0;
            for (std::size_t index = 1; index < pixels.size(); index += 4)
            {
                finite = finite && std::isfinite(pixels[index]);
                peak = std::max(peak, pixels[index]);
                flux += pixels[index];
            }
            CHECK(finite);
            CHECK(peak <= 65504);
            if (attachment == 0 && exposure > 1e10f)
                CHECK(flux > 0);
            else
                CHECK(flux == doctest::Approx(
                    10 * pixelArea * (attachment == 0 ? exposure : .25f)).epsilon(.002).scale(0));
        }
        REQUIRE(glGetError() == GL_NO_ERROR);
    }
    glDisable(GL_PROGRAM_POINT_SIZE);
    glDeleteTextures(2, textures);
    glActiveTexture(GL_TEXTURE0);
}

TEST_CASE("Dust columns survive near-plane clipping without double scattering")
{
    DustRayFixture fixture;
    constexpr float radius = .0707106781f;
    constexpr float length = 1e10f;
    const std::array vertices{
        -1.0f, -1.0f, -radius * length, 3.0f, -1.0f, -radius * length,
        -1.0f, 3.0f, -radius * length,
        -1.0f, -1.0f, radius * length, 3.0f, -1.0f, radius * length,
        -1.0f, 3.0f, radius * length,
    };
    auto buffer = celestia::gl::Buffer::create(celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }), celestia::gl::Buffer::BufferUsage::StaticDraw);
    celestia::gl::VertexObject mesh(celestia::gl::VertexObject::Primitive::Triangles);
    mesh.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
        celestia::gl::VertexObject::DataType::Float, false, 3 * sizeof(float), 0);
    fixture.renderer.getShaderManager().setPhysicalLightScale(.25f);
    fixture.shader->use();
    fixture.shader->vec4Param("dustLightPosition[0]") = Eigen::Vector4f(10000, .5f, 0, 1e-8f);
    fixture.shader->vec3Param("dustLightColor[0]") = Eigen::Vector3f::Constant(1e8f);

    for (bool reverse : { false, true })
    for (bool perspective : { false, true })
    {
        CAPTURE(reverse);
        CAPTURE(perspective);
        fixture.setRay(Eigen::Vector3f(0, .5f, reverse ? 10 : -10),
                       Eigen::Vector3f(0, .5f, 0), Eigen::Vector3f(0, 0, -1));
        auto draw = [&](float clipOffset, bool occluded = false)
        {
            REQUIRE(fixture.target.bind());
            Renderer::PipelineState state;
            state.depthMask = true;
            fixture.renderer.setPipelineState(state);
            const float depth = occluded ? 0 : 1;
            const float black[]{ 0, 0, 0, 0 };
            glClearBufferfv(GL_DEPTH, 0, &depth);
            glClearBufferfv(GL_COLOR, 0, black);
            glClearBufferfv(GL_COLOR, 1, black);
            state.depthMask = false;
            state.depthTest = true;
            state.blending = true;
            state.blendFunc.src = GL_ONE;
            state.blendFunc.dst = GL_ONE;
            fixture.renderer.setPipelineState(state);
            Eigen::Matrix4f projection = Eigen::Matrix4f::Identity();
            projection(2, 2) = (reverse ? -1 : 1) / length;
            projection(2, 3) = clipOffset;
            projection(3, 2) = perspective ? .1f * projection(2, 2) : 0;
            fixture.shader->use();
            fixture.shader->setMVPMatrices(projection);
            glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, 0, 0, -1);
            mesh.draw(3, 0);
            glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, 0, 0, 1);
            mesh.draw(3, 3);
            DustRayFixture::Pixel pixel;
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, pixel.display.data());
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, pixel.meter.data());
            REQUIRE(glGetError() == GL_NO_ERROR);
            return pixel;
        };
        auto ordinary = draw(0);
        REQUIRE(ordinary.display[0] > 0);
        REQUIRE(ordinary.meter[0] > 0);
        for (float offset : { -.92f, -.94f, -.98f, -1.02f })
        {
            CAPTURE(offset);
            auto clipped = draw(offset);
            for (int channel = 0; channel < 3; ++channel)
            {
                CHECK(clipped.display[channel] ==
                      doctest::Approx(ordinary.display[channel]).epsilon(.002).scale(0));
                CHECK(clipped.meter[channel] ==
                      doctest::Approx(ordinary.meter[channel]).epsilon(.002).scale(0));
            }
        }
        auto blocked = draw(-.98f, true);
        CHECK(blocked.display[0] == 0);
        CHECK(blocked.meter[0] == 0);
    }
}

TEST_CASE("Dust columns scatter multiple lights with independent display and meter exposure")
{
    DustRayFixture fixture;
    auto& manager = fixture.renderer.getShaderManager();
    const Eigen::Vector3f tint(1.0f, 0.5f, 0.25f);
    for (bool inside : { false, true })
    for (bool occluded : { false, true })
    for (int lights : { 0, 1, 2 })
        for (float exposure : { 0.5f, 4.0f })
        {
            CAPTURE(inside);
            CAPTURE(occluded);
            CAPTURE(lights);
            CAPTURE(exposure);
            manager.setCameraExposure(exposure);
            manager.setPhysicalLightScale(0.25f / exposure);
            fixture.setRay(Eigen::Vector3f(0, .5f, inside ? 0 : -10),
                           Eigen::Vector3f(0, .5f, inside ? std::sqrt(.005f) : 0),
                           Eigen::Vector3f(0, 0, inside ? 1 : -1));
            fixture.shader->intParam("dustLightCount") = lights;
            for (int i = 0; i < lights; ++i)
            {
                auto index = std::to_string(i);
                fixture.shader->vec4Param(("dustLightPosition[" + index + "]").c_str()) =
                    Eigen::Vector4f(10000.0f, 0.5f, 0.0f, 1.0e-8f);
                fixture.shader->vec3Param(("dustLightColor[" + index + "]").c_str()) = tint * 1.0e8f;
            }
            auto pixel = fixture.pixel(occluded);
            float column = 0.25f * std::sqrt(0.005f) * 16.0f / 15.0f;
            if (occluded)
                column = 0;
            else if (inside)
                column *= 0.5f;
            for (int channel = 0; channel < 3; ++channel)
            {
                float expected = lights * tint[channel] * column / (4.0f * std::numbers::pi_v<float>);
                if (expected == 0)
                {
                    CHECK(pixel.display[channel] == 0);
                    CHECK(pixel.meter[channel] == 0);
                }
                else
                {
                    CHECK(pixel.display[channel] == doctest::Approx(expected * exposure).epsilon(0.01).scale(0));
                    CHECK(pixel.meter[channel] == doctest::Approx(expected * 0.25f).epsilon(0.01).scale(0));
                }
            }
            CHECK(glGetError() == GL_NO_ERROR);
        }
}

TEST_CASE("Dust sungrazer columns resolve steep illumination from either viewing direction")
{
    DustRayFixture fixture;
    for (double distance : { .001, .01, .1 })
    for (float asymmetry : { -.6f, 0.0f, .95f })
    for (bool reverse : { false, true })
    {
        CAPTURE(distance);
        CAPTURE(asymmetry);
        CAPTURE(reverse);
        fixture.setRay(Eigen::Vector3f(0, reverse ? 4 : -3, 0),
                       Eigen::Vector3f(0, reverse ? 1 : 0, 0),
                       Eigen::Vector3f(0, reverse ? 1 : -1, 0));
        fixture.shader->floatParam("dustAsymmetry") = asymmetry;
        fixture.shader->vec4Param("dustLightPosition[0]") =
            Eigen::Vector4f(0, -distance, 0, .25 * distance * distance);
        double a = 1 + distance;
        double integral = a * a * (1 / distance - 1 / a) -
                          2 * a * std::log(a / distance) + 1;
        double phase = celestia::engine::detail::dustScatteringPhase(reverse ? 1 : -1, asymmetry);
        CHECK(fixture.radiance() ==
              doctest::Approx(integral * phase).epsilon(.002).scale(0));
    }
}

TEST_CASE("Dust exposure recovers extreme finite products independently for display and metering")
{
    DustRayFixture fixture;
    fixture.setRay(Eigen::Vector3f(0, -3, 0), Eigen::Vector3f::Zero(), Eigen::Vector3f(0, -1, 0));
    fixture.shader->vec4Param("dustLightPosition[0]") = Eigen::Vector4f(0, -5e-6f, 0, 1e-14f);
    auto scale = celestia::engine::detail::cometDustColumnScale(
        1e6f, 1000.0 / 149597870.7, 8, 1e7f, .001);
    REQUIRE(scale.has_value());
    float light = celestia::astro::lumToIrradiance(.01f, 1e8f) * .1f;
    struct Scenario
    {
        float columnScale;
        float light;
        float exposure;
        float meterScale;
    };
    const std::array scenarios{
        Scenario{ *scale, light, 1e-37f, 1 },
        Scenario{ *scale, light, 1, 1 },
        Scenario{ *scale, light, 1, 1e-37f },
        Scenario{ 1e-25f, 1e-20f, 1e38f, .25f },
        Scenario{ 1e-20f, 1e-20f, 1e-4f, 1e38f },
        Scenario{ *scale, light, 1e-37f, 0 },
        Scenario{ 0, light, 1, 1 },
    };
    constexpr double distance = 5e-6;
    double column = (1 / distance + 2 - 2 * (1 + distance) * std::log((1 + distance) / distance)) /
                    (4 * std::numbers::pi);
    for (const auto& scenario : scenarios)
    {
        CAPTURE(scenario.columnScale);
        CAPTURE(scenario.light);
        CAPTURE(scenario.exposure);
        CAPTURE(scenario.meterScale);
        auto& manager = fixture.renderer.getShaderManager();
        manager.setCameraExposure(scenario.exposure);
        manager.setPhysicalLightScale(scenario.meterScale);
        fixture.shader->use();
        fixture.shader->floatParam("columnScale") = scenario.columnScale;
        fixture.shader->vec3Param("dustLightColor[0]") =
            Eigen::Vector3f(scenario.light, 0, scenario.light * .5f);
        auto pixel = fixture.pixel();
        for (int channel = 0; channel < 3; ++channel)
        {
            double tint = channel == 0 ? 1 : (channel == 1 ? 0 : .5);
            double exposed = column * scenario.columnScale * scenario.light * tint * scenario.exposure;
            auto check = [](float actual, double expected)
            {
                CHECK(std::isfinite(actual));
                expected = std::min(expected, 65504.0);
                if (expected < 0x1p-25)
                    CHECK(actual == 0);
                else
                    CHECK(actual == doctest::Approx(expected).epsilon(.005).scale(0));
            };
            check(pixel.display[channel], exposed);
            check(pixel.meter[channel], exposed * scenario.meterScale);
        }
    }
}

TEST_CASE("Dust close-source quadrature covers both sides of each light's closest approach")
{
    DustRayFixture fixture;
    fixture.shader->intParam("dustLightCount") = 2;
    constexpr std::array sources{ std::array{ .01, .2 }, std::array{ -.04, .8 } };
    for (unsigned int light = 0; light < sources.size(); ++light)
    {
        auto index = std::to_string(light);
        fixture.shader->vec4Param(("dustLightPosition[" + index + "]").c_str()) =
            Eigen::Vector4f(sources[light][0], sources[light][1], 0, 1e-8f);
        fixture.shader->vec3Param(("dustLightColor[" + index + "]").c_str()) = Eigen::Vector3f::Ones();
    }
    for (float asymmetry : { -.6f, 0.0f, .95f })
    for (double start : { 0.0, .5 })
    {
        CAPTURE(asymmetry);
        CAPTURE(start);
        fixture.setRay(Eigen::Vector3f(0, start == 0 ? -3 : start, 0),
                       Eigen::Vector3f(0, start == 0 ? 0 : 1, 0),
                       Eigen::Vector3f(0, start == 0 ? -1 : 1, 0));
        fixture.shader->floatParam("dustAsymmetry") = asymmetry;
        double expected = 0;
        constexpr int intervals = 16384;
        for (int i = 0; i <= intervals; ++i)
        {
            double y = start + (1 - start) * i / intervals;
            double weight = i == 0 || i == intervals ? 1 : (i % 2 == 0 ? 2 : 4);
            for (const auto& source : sources)
            {
                double dy = y - source[1];
                double squaredDistance = source[0] * source[0] + dy * dy;
                double cosine = -dy / std::sqrt(squaredDistance);
                double denominator = 1 + asymmetry * asymmetry - 2 * asymmetry * cosine;
                double phase = (1 - asymmetry * asymmetry) /
                               (4 * std::numbers::pi * denominator * std::sqrt(denominator));
                expected += weight * (1 - y) * (1 - y) * phase / squaredDistance;
            }
        }
        expected *= (1 - start) / (3 * intervals);
        CHECK(fixture.radiance() ==
              doctest::Approx(expected).epsilon(.005).scale(0));
    }
}

TEST_CASE("Night and material emission bypass reflected albedo and preserve physical metering")
{
    MeterFixture fixture(true);
    FramebufferObject source(32, 32, Attachments, 1, true);
    REQUIRE(source.isValid());
    fixture.renderer.setViewport(0, 0, 32, 32);
    auto& manager = fixture.renderer.getShaderManager();
    constexpr std::array vertices{ -1.0f, -1.0f, 0.0f, 3.0f, -1.0f, 0.0f,
                                  -1.0f, 3.0f, 0.0f };
    celestia::gl::VertexObject triangle(celestia::gl::VertexObject::Primitive::Triangles);
    auto buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array, std::as_bytes(std::span{ vertices }),
        celestia::gl::Buffer::BufferUsage::StaticDraw);
    triangle.setCount(3);
    triangle.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
                            celestia::gl::VertexObject::DataType::Float, false,
                            3 * sizeof(float), 0);
    glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, 0, 0, 1);
    glVertexAttrib2f(CelestiaGLProgram::TextureCoord0AttributeIndex, 0.5f, 0.5f);

    std::array<GLuint, 3> textures{};
    glGenTextures(3, textures.data());
    const std::array texels{
        std::array{ 0.0f, 0.0f, 0.0f, 1.0f },
        std::array{ 0.5f, 0.25f, 0.125f, 1.0f },
        std::array{ 0.125f, 0.25f, 0.5f, 1.0f },
    };
    for (unsigned int index = 0; index < textures.size(); ++index)
    {
        glActiveTexture(GL_TEXTURE0 + index);
        glBindTexture(GL_TEXTURE_2D, textures[index]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT,
                     texels[index].data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    const Eigen::Vector3f emission(0.25f, 0.125f, 0.5f);
    for (auto model : { LightingModel::DiffuseModel, LightingModel::LunarLambertModel,
                        LightingModel::PerPixelSpecularModel })
        for (unsigned int lights : { 0U, 1U, 2U })
            for (float exposure : { 0.25f, 4.0f })
                for (float reflectance : { 0.0f, 1.0f })
                    for (bool day : { false, true })
                {
                    CAPTURE(model);
                    CAPTURE(lights);
                    CAPTURE(exposure);
                    CAPTURE(reflectance);
                    CAPTURE(day);
                    ShaderProperties properties;
                    properties.lightModel = model;
                    properties.nLights = lights;
                    properties.texUsage = TexUsage::DiffuseTexture | TexUsage::NightTexture |
                                          TexUsage::EmissiveTexture;
                    properties.effects = LightingEffects::SurfaceEmission;
                    auto* shader = manager.getShader(properties);
                    REQUIRE(shader != nullptr);
                    manager.setCameraExposure(exposure);
                    manager.setPhysicalLightScale(0.5f / exposure);
                    REQUIRE(source.bind());
                    fixture.renderer.setPipelineState({});
                    shader->use();
                    shader->setMVPMatrices(Eigen::Matrix4f::Identity());
                    LightingState lighting;
                    lighting.nLights = lights;
                    lighting.radianceScale = 100.0f;
                    lighting.surfaceReflectanceScale = reflectance;
                    lighting.surfaceDimming = 0.25f;
                    for (unsigned int index = 0; index < lights; ++index)
                    {
                        lighting.lights[index].color = Color::White;
                        lighting.lights[index].irradiance = 10.0f;
                        lighting.lights[index].direction_obj =
                            Eigen::Vector3f(0.0f, 0.0f, day ? 1.0f : -1.0f);
                    }
                    shader->setLightParameters(lighting, Eigen::Vector3f::Zero(),
                                                Eigen::Vector3f::Zero(), emission, 0.37f);
                    shader->nightEmissiveScale = 2.0f;
                    shader->materialEmissiveScale = 3.0f;
                    shader->emissionDimming = 0.25f;
                    shader->lunarLambert = 0.5f;
                    shader->shininess = 4.0f;
                    triangle.draw();
                    std::array<float, 4> color{}, meter{};
                    glReadBuffer(GL_COLOR_ATTACHMENT0);
                    glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, color.data());
                    glReadBuffer(GL_COLOR_ATTACHMENT1);
                    glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, meter.data());
                    for (std::size_t channel = 0; channel < 3; ++channel)
                    {
                        float nightScale = day && lights > 0 ? 0.0f : 2.0f;
                        float expected = emission[channel] + texels[1][channel] * nightScale +
                                         texels[2][channel] * 3.0f;
                        CHECK(color[channel] ==
                              doctest::Approx(expected * exposure * 0.25f).epsilon(0.002));
                        CHECK(meter[channel] ==
                              doctest::Approx(expected * 0.5f).epsilon(0.002));
                    }
                    CHECK(color[3] == doctest::Approx(0.37f).epsilon(0.002));
                    CHECK(meter[3] == doctest::Approx(0.37f).epsilon(0.002));
                    CHECK(glGetError() == GL_NO_ERROR);
                }
    ShaderProperties unlitProperties;
    unlitProperties.lightModel = LightingModel::EmissiveModel;
    unlitProperties.effects = LightingEffects::CalibratedEmission;
    unlitProperties.texUsage = TexUsage::DiffuseTexture | TexUsage::EmissiveTexture;
    auto* unlit = manager.getShader(unlitProperties);
    REQUIRE(unlit != nullptr);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, textures[2]);
    for (float scale : { 0.0f, 3.0f })
    {
        CAPTURE(scale);
        manager.setCameraExposure(2.0f);
        manager.setPhysicalLightScale(0.25f);
        fixture.renderer.setPipelineState({});
        unlit->use();
        unlit->setMVPMatrices(Eigen::Matrix4f::Identity());
        unlit->lights.diffuse[0] = Eigen::Vector3f::Zero();
        unlit->materialEmission = emission;
        unlit->emissiveScale = scale;
        unlit->opacity = 0.37f;
        unlit->emissionDimming = 1.0f;
        triangle.draw();
        std::array<float, 4> color{}, meter{};
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, color.data());
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, meter.data());
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            float expected = (emission[channel] + texels[2][channel]) * scale;
            CHECK(color[channel] == doctest::Approx(expected * 2.0f).epsilon(0.002));
            CHECK(meter[channel] == doctest::Approx(expected * 0.5f).epsilon(0.002));
        }
        CHECK(color[3] == doctest::Approx(0.37f).epsilon(0.002));
        CHECK(glGetError() == GL_NO_ERROR);
    }
    glDeleteTextures(3, textures.data());
}

TEST_CASE("Lit and unlit CMOD emission decode once without tinting by diffuse color")
{
    for (bool linear : { false, true })
    {
        MeterFixture fixture(linear);
        FramebufferObject source(32, 32, Attachments, 1, true);
        REQUIRE(source.isValid());
        REQUIRE(source.bind());
        fixture.renderer.setViewport(0, 0, 32, 32);
        fixture.renderer.getShaderManager().setCameraExposure(2.0f);
        fixture.renderer.getShaderManager().setPhysicalLightScale(0.25f);
        constexpr std::array vertices{ -1.0f, -1.0f, 0.0f, 3.0f, -1.0f, 0.0f,
                                      -1.0f, 3.0f, 0.0f };
        celestia::gl::VertexObject triangle(celestia::gl::VertexObject::Primitive::Triangles);
        auto buffer = celestia::gl::Buffer::create(
            celestia::gl::Buffer::TargetHint::Array, std::as_bytes(std::span{ vertices }),
            celestia::gl::Buffer::BufferUsage::StaticDraw);
        triangle.setCount(3);
        triangle.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
                                celestia::gl::VertexObject::DataType::Float, false,
                                3 * sizeof(float), 0);
        glVertexAttrib3f(CelestiaGLProgram::NormalAttributeIndex, 0, 0, 1);
        const Eigen::Matrix4f identity = Eigen::Matrix4f::Identity();
        LightingState lighting;
        GLSL_RenderContext lit(&fixture.renderer, lighting, 1.0f,
                               Eigen::Quaternionf::Identity(), &identity, &identity);
        GLSLUnlit_RenderContext unlit(&fixture.renderer, &identity, &identity);
        lit.setEmissiveScale(3.0f);
        unlit.setEmissiveScale(linear ? 3.0f : 1.0f);
        cmod::Material material;
        material.diffuse = cmod::Color(0.0f, 0.0f, 0.0f);
        material.emissive = cmod::Color(0.5f, 0.25f, 0.125f);
        material.opacity = 0.37f;
        for (RenderContext* context : { static_cast<RenderContext*>(&lit),
                                        static_cast<RenderContext*>(&unlit) })
        {
            CAPTURE(linear);
            CAPTURE(context == &unlit);
            context->setMaterial(&material, RenderContext::MaterialColorSpace::sRGB);
            fixture.renderer.setPipelineState({});
            triangle.draw();
            std::array<float, 4> color{}, meter{};
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, color.data());
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, meter.data());
            Eigen::Vector3f expected = material.emissive.linearize(linear).toVector3();
            if (linear)
                expected *= 3.0f;
            else if (context == &unlit)
                expected.setZero();
            else
                expected = Color(material.emissive.toVector3()).toVector3();
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                CHECK(color[channel] == doctest::Approx(expected[channel] * 2.0f).epsilon(0.002));
                CHECK(meter[channel] == doctest::Approx(expected[channel] * 0.5f).epsilon(0.002));
            }
            CHECK(color[3] == doctest::Approx(0.37f).epsilon(0.002));
            CHECK(glGetError() == GL_NO_ERROR);
        }
    }
}

TEST_CASE("Atmospheric transmission attenuates visual and physical light equally")
{
    MeterFixture fixture(true);
    FramebufferObject source(32, 32, Attachments, 1, true);
    REQUIRE(source.isValid());
    fixture.renderer.setViewport(0, 0, 32, 32);
    auto& manager = fixture.renderer.getShaderManager();

    constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, 3.0f, -1.0f, 1.0f,
                                  -1.0f, 3.0f, 1.0f };
    celestia::gl::VertexObject triangle(celestia::gl::VertexObject::Primitive::Triangles);
    auto buffer = celestia::gl::Buffer::create(
        celestia::gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }),
        celestia::gl::Buffer::BufferUsage::StaticDraw);
    triangle.setCount(3);
    triangle.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 3,
                            celestia::gl::VertexObject::DataType::Float, false,
                            3 * sizeof(float), 0);

    Atmosphere atmosphere;
    atmosphere.mieCoeff = 0.05f;
    atmosphere.mieScaleHeight = 0.1f;
    atmosphere.rayleighCoeff = Eigen::Vector3f(0.1f, 0.2f, 0.3f);
    atmosphere.rayleighScaleHeight = 0.2f;
    atmosphere.absorptionCoeff = Eigen::Vector3f(0.05f, 0.1f, 0.2f);
    const float visual[]{ 4.0f, 2.0f, 1.0f, 1.0f };
    const float physical[]{ 0.5f, 0.25f, 0.125f, 1.0f };
    auto read = [](GLenum attachment)
    {
        std::array<float, 4> color{};
        glReadBuffer(attachment);
        glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, color.data());
        return color;
    };

    for (bool separate : { false, true })
    {
        CAPTURE(separate);
        ShaderProperties properties{};
        properties.lightModel = LightingModel::AtmosphereModel;
        properties.texUsage = TexUsage::Scattering;
        properties.effects = LightingEffects::AtmosphereTransmission;
        properties.separateRayleighMieScaleHeights = separate;
        auto* shader = manager.getShader(properties);
        REQUIRE(shader != nullptr);
        std::array<float, 4> reference{};
        for (float exposure : { 0.25f, 4.0f })
            for (float sensorScale : { 0.125f, 2.0f })
                for (float dimming : { 0.25f, 2.0f })
                {
                    CAPTURE(exposure);
                    CAPTURE(sensorScale);
                    CAPTURE(dimming);
                    REQUIRE(source.bind());
                    manager.setCameraExposure(exposure);
                    manager.setPhysicalLightScale(sensorScale);
                    shader->use();
                    shader->setMVPMatrices(Eigen::Matrix4f::Identity());
                    shader->eyePosition = Eigen::Vector3f(0.0f, 0.0f, 0.9f);
                    shader->setAtmosphereParameters(atmosphere, 0.8f, 1.0f, 1.0f, 16, 0.001f);
                    shader->emissionDimming = dimming;
                    fixture.renderer.setPipelineState({});
                    triangle.draw();
                    auto transmission = read(GL_COLOR_ATTACHMENT0);
                    auto meterTransmission = read(GL_COLOR_ATTACHMENT1);
                    if (reference[3] == 0.0f)
                        reference = transmission;
                    for (std::size_t channel = 0; channel < 3; ++channel)
                    {
                        CHECK(transmission[channel] > 0.0f);
                        CHECK(transmission[channel] < 1.0f);
                        CHECK(transmission[channel] == doctest::Approx(reference[channel]));
                        CHECK(meterTransmission[channel] ==
                              doctest::Approx(transmission[channel]));
                    }

                    glClearBufferfv(GL_COLOR, 0, visual);
                    glClearBufferfv(GL_COLOR, 1, physical);
                    Renderer::PipelineState state;
                    state.blending = true;
                    state.blendFunc = { GL_ZERO, GL_SRC_COLOR };
                    fixture.renderer.setPipelineState(state);
                    triangle.draw();
                    auto attenuatedVisual = read(GL_COLOR_ATTACHMENT0);
                    auto attenuatedPhysical = read(GL_COLOR_ATTACHMENT1);
                    for (std::size_t channel = 0; channel < 3; ++channel)
                    {
                        CHECK(attenuatedVisual[channel] ==
                              doctest::Approx(visual[channel] * transmission[channel])
                                  .epsilon(0.002));
                        CHECK(attenuatedPhysical[channel] ==
                              doctest::Approx(physical[channel] * transmission[channel])
                                  .epsilon(0.002));
                    }
                    CHECK(glGetError() == GL_NO_ERROR);
                }

        Atmosphere transparent = atmosphere;
        transparent.mieCoeff = 0.0f;
        transparent.rayleighCoeff.setZero();
        transparent.absorptionCoeff.setZero();
        shader->setAtmosphereParameters(transparent, 0.8f, 1.0f, 1.0f, 16, 0.001f);
        glClearBufferfv(GL_COLOR, 0, visual);
        glClearBufferfv(GL_COLOR, 1, physical);
        triangle.draw();
        auto unchangedVisual = read(GL_COLOR_ATTACHMENT0);
        auto unchangedPhysical = read(GL_COLOR_ATTACHMENT1);
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            CHECK(unchangedVisual[channel] == doctest::Approx(visual[channel]));
            CHECK(unchangedPhysical[channel] == doctest::Approx(physical[channel]));
        }
        CHECK(glGetError() == GL_NO_ERROR);
    }
}

TEST_CASE("Physical metering covers isolated pixels and non-power-of-two edges")
{
    MeterFixture fixture;
    for (auto size : std::array{ std::array{ 321, 193 }, std::array{ 2048, 1536 } })
    {
        FramebufferObject source(size[0], size[1], Attachments, 1, true);
        REQUIRE(source.isValid());
        for (auto pixel : std::array{
                 std::array{ 0, 0 }, std::array{ 2, 1 }, std::array{ 65, 34 },
                 std::array{ size[0] - 1, size[1] - 1 } })
        {
            CAPTURE(size);
            CAPTURE(pixel);
            fixture.clear(source);
            fixture.light(pixel[0], pixel[1], 1, 1, 4);
            AutoExposure meter(1);
            fixture.measure(meter, source);
            CHECK(std::abs(std::log2(meter.exposure() / 4.5f)) < 0.025f);
        }
    }
}

TEST_CASE("Highlight rejection remains continuous as retained light appears")
{
    MeterFixture fixture;
    FramebufferObject source(256, 256, Attachments, 1, true);
    REQUIRE(source.isValid());
    float previous = 0;
    for (int pixels = 653; pixels <= 659; ++pixels)
    {
        CAPTURE(pixels);
        fixture.clear(source);
        fixture.light(0, 0, 256, pixels / 256, 4);
        fixture.light(0, pixels / 256, pixels % 256, 1, 4);
        AutoExposure meter(1);
        fixture.measure(meter, source);
        double retained = std::max(0.0, pixels - 65536 * 0.01);
        double mean = 4 * (0.01 + 0.99 * retained / pixels);
        CHECK(std::abs(std::log2(meter.exposure() / (0.18 / mean))) < 0.025);
        if (previous > 0)
            CHECK(std::abs(std::log2(meter.exposure() / previous)) < 0.25f);
        previous = meter.exposure();
    }
}

TEST_CASE("Clipped sparse light recovers sensor range without adapting to censored values")
{
    MeterFixture fixture;
    FramebufferObject source(321, 193, Attachments, 1, true);
    REQUIRE(source.isValid());
    for (float initial : { 1.0f, 32.0f, AutoExposure::MaximumExposure })
    {
        CAPTURE(initial);
        AutoExposure meter(initial);
        for (int frame = 0; frame < 8; ++frame)
        {
            fixture.clear(source);
            fixture.light(2, 1, 1, 1, 1.0e9f * meter.meterExposure());
            fixture.measure(meter, source, frame * 0.1);
            if (frame == 0)
            {
                CHECK(meter.exposure() == doctest::Approx(initial));
                CHECK(meter.meterExposure() < initial);
            }
        }
        CHECK(std::abs(std::log2(meter.exposure() / 1.8e-8f)) < 0.025f);
    }
}

TEST_CASE("Faint diffuse light receives long automatic exposure and recovers in bright scenes")
{
    MeterFixture      fixture;
    FramebufferObject source(64, 64, Attachments, 1, true);
    REQUIRE(source.isValid());
    for (float luminance : { 4e-6f, 1e-7f })
    {
        CAPTURE(luminance);
        AutoExposure meter(1);
        for (int frame = 0; frame <= 32; ++frame)
        {
            fixture.clear(source);
            fixture.light(0, 0, 64, 64, luminance * meter.meterExposure());
            fixture.measure(meter, source, frame * .25);
        }
        double expected = std::min(0.18 / (luminance * .9901), 65536.0);
        CHECK(std::abs(std::log2(meter.exposure() / expected)) < .025);
        for (int frame = 33; frame <= 64; ++frame)
        {
            fixture.clear(source);
            fixture.light(0, 0, 64, 64, meter.meterExposure());
            fixture.measure(meter, source, frame * .25);
        }
        CHECK(std::abs(std::log2(meter.exposure() / (0.18 / .9901))) < .025);
    }
}

TEST_CASE("Faint sky backgrounds do not dominate automatic exposure coverage")
{
    MeterFixture      fixture;
    FramebufferObject source(256, 256, Attachments, 1, true);
    REQUIRE(source.isValid());
    float reference = 0;
    for (float background : { 0.0f, 1e-7f })
    {
        fixture.clear(source);
        fixture.light(0, 0, 256, 256, background);
        fixture.light(0, 0, 32, 32, 4);
        AutoExposure meter(1);
        fixture.measure(meter, source);
        if (reference == 0)
            reference = meter.exposure();
        else
            CHECK(std::abs(std::log2(meter.exposure() / reference)) < .05f);
    }
}

TEST_CASE("Physical measurements do not depend on display exposure")
{
    MeterFixture      fixture;
    FramebufferObject source(321, 193, Attachments, 1, true);
    REQUIRE(source.isValid());
    fixture.clear(source);
    fixture.light(2, 1, 1, 1, 4);
    for (float display : { 0.001f, 1.0f, 1000.0f })
    {
        CAPTURE(display);
        fixture.renderer.setCameraExposure(display);
        AutoExposure meter(1);
        fixture.measure(meter, source);
        CHECK(std::abs(std::log2(meter.exposure() / 4.5f)) < 0.025f);
    }
}

TEST_CASE("Legacy halo sprites and billboards are visual-only without changing ordinary stars")
{
    MeterFixture fixture;
    FramebufferObject source(32, 32, Attachments, 1, true);
    REQUIRE(source.isValid());
    const Eigen::Matrix4f identity = Eigen::Matrix4f::Identity();
    fixture.renderer.setCurrentProjectionMatrix(identity);
    fixture.renderer.setCurrentModelViewMatrix(identity);
    fixture.renderer.setViewport(0, 0, 32, 32);
    fixture.renderer.getShaderManager().setPhysicalLightScale(1);

    GLuint texture{};
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const float texel[]{ 0.5f, 0.25f, 0.125f, 1 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    for (bool billboard : { false, true })
        for (bool visualOnly : { false, true })
            for (float exposure : { 1.0e-8f, 2.0f })
            {
                CAPTURE(billboard);
                CAPTURE(visualOnly);
                CAPTURE(exposure);
                REQUIRE(source.bind());
                const float black[]{ 0, 0, 0, 0 };
                const float physical[]{ 0.25f, 0.5f, 0.75f, 1 };
                glClearBufferfv(GL_COLOR, 0, black);
                glClearBufferfv(GL_COLOR, 1, physical);
                fixture.renderer.getShaderManager().setCameraExposure(exposure);
                Renderer::PipelineState state;
                state.blending = true;
                state.blendFunc = { GL_SRC_ALPHA, GL_ONE };
                fixture.renderer.setPipelineState(state);
                if (billboard)
                {
                    celestia::render::LegacyLargeStarRenderer buffer(fixture.renderer, 1, false);
                    buffer.start(visualOnly ? StaticShaderOptions::VisualOnly : StaticShaderOptions::None);
                    buffer.addStar(Eigen::Vector3f::Zero(), Color::White, 8);
                    buffer.finish();
                }
                else
                {
                    PointStarVertexBuffer buffer(fixture.renderer, 1);
                    buffer.startSprites(false, visualOnly);
                    buffer.addStar(Eigen::Vector3f::Zero(), Color::White, 8, 1);
                    buffer.finish();
                }
                std::array<float, 4> color{}, meter{};
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, color.data());
                glReadBuffer(GL_COLOR_ATTACHMENT1);
                glReadPixels(16, 16, 1, 1, GL_RGBA, GL_FLOAT, meter.data());
                for (std::size_t channel = 0; channel < 3; ++channel)
                {
                    float expected = texel[channel] * (visualOnly ? 1.0f : exposure);
                    CHECK(color[channel] == doctest::Approx(expected).epsilon(0.002));
                    CHECK(meter[channel] == doctest::Approx(
                        physical[channel] + (visualOnly ? 0.0f : expected)).epsilon(0.002));
                }
                CHECK(glGetError() == GL_NO_ERROR);
            }
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &texture);
}

TEST_SUITE_END();
