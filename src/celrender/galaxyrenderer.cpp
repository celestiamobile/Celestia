// galaxyrenderer.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "galaxyrenderer.h"
#include "galaxyvolumerenderer.h"

#include <cassert>
#include <cstddef>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>

#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/glsupport.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celengine/texture.h>
#include <celmath/geomutil.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>

using celestia::engine::GalacticFormManager;

namespace celestia::render
{
namespace
{
constexpr int kGalaxyTextureSize = 128;
constexpr float kSpriteScaleFactor = 1.0f / 1.55f;
// Limit the broadest glow sprites to 8% of the galaxy diameter. Taper
// their weight above half that radius so the central samples don't dominate.
constexpr float kMaxSpriteRadius = 0.08f;

void
galaxyTextureEval(float u, float v, std::byte *pixel)
{
    float r = std::max(0.0f, 0.9f - std::hypot(u, v));
    *pixel = static_cast<std::byte>(r * 255.99f);
}

void
colorTextureEval(float u, float /*v*/, std::byte *pixel)
{
    auto i = static_cast<int>((u * 0.5f + 0.5f) * 255.99f); // [-1, 1] -> [0, 255]

    // generic Hue profile as deduced from true-color imaging for spirals
    // Hue in degrees
    float hue = (i < 28)
        ? 25.0f * std::tanh(0.0615f * static_cast<float>(27 - i))
        : 245.0f;
    Color::fromHSV(hue, 0.20f, 1.0f).get(std::span<std::byte, 4>(pixel, 4));
}

} // anonymous namespace

struct GalaxyRenderer::RenderData
{
    explicit RenderData(gl::VertexObject &&vo) :
        vo(std::move(vo))
    {
    }

    gl::VertexObject vo;
    std::vector<float> cumulativeWeight;
};

struct GalaxyRenderer::Object
{
    Object(const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ, const Galaxy *galaxy) :
        offset(offset),
        brightness(brightness),
        nearZ(nearZ),
        farZ(farZ),
        galaxy(galaxy)
    {
    }

    Eigen::Vector3f offset; // distance to the galaxy
    float           brightness;
    float           nearZ;  // if nearZ != & farZ != then use custom projection matrix
    float           farZ;
    const Galaxy   *galaxy;
};

GalaxyRenderer::GalaxyRenderer(Renderer &renderer) :
    m_volumeRenderer(std::make_unique<GalaxyVolumeRenderer>(renderer)),
    m_renderer(renderer)
{
    m_objects.reserve(1024);
}

GalaxyRenderer::~GalaxyRenderer() = default; // define here as Object is not defined in the header file

void
GalaxyRenderer::update(const Eigen::Quaternionf &viewerOrientation, float pixelSize, float fov, float zoom)
{
    m_viewerOrientation = viewerOrientation;
    m_viewMat = viewerOrientation.conjugate().toRotationMatrix();
    m_pixelSize = pixelSize;
    m_fov = fov;
    m_zoom = zoom;
}

void
GalaxyRenderer::add(const Galaxy *galaxy, const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ)
{
    if (!m_renderer.usesCalibratedLighting())
        brightness *= 1.f + 4.f * Galaxy::getLightGain();
    m_objects.emplace_back(offset, brightness, nearZ, farZ, galaxy);
}

void
GalaxyRenderer::preload(const Galaxy& galaxy, engine::ResourceSystem& system)
{
    m_volumeRenderer->request(galaxy, system);
}

void
GalaxyRenderer::purgeStale(const engine::ResourceSystem& system)
{
    m_volumeRenderer->purgeStale(system);
}

void
GalaxyRenderer::render(engine::ResourceSystem& system)
{
    bool drawVolumes = !m_objects.empty() && m_renderer.usesVolumetricGalaxies();
    if (drawVolumes)
    {
        std::erase_if(m_objects, [&](const Object& obj) {
            if (!obj.galaxy->hasVolume())
                return false;
            Eigen::Matrix4f projection;
            if (obj.nearZ != 0 && obj.farZ != 0)
                m_renderer.buildProjectionMatrix(projection, obj.nearZ, obj.farZ, m_zoom);
            else
                projection = m_renderer.getProjectionMatrix();
            return m_volumeRenderer->render(*obj.galaxy, obj.offset, projection, m_pixelSize, obj.brightness, system);
        });
    }

    // A point-only or empty batch never drew a volume into the scene.
    m_renderer.clearSceneIfNeeded();
    if (drawVolumes)
        m_volumeRenderer->flush();
    if (m_objects.empty())
        return;

    CelestiaGLProgram *prog =  m_renderer.getShaderManager().getShader(StaticShader::Galaxy);
    if (prog == nullptr)
    {
        m_objects.clear();
        return;
    }

    initializeGL(prog);

    bindTextures();

    prog->use();
    prog->samplerParam("galaxyTex") = 0;
    prog->samplerParam("colorTex") = 1;
    prog->mat3Param("viewMat") = m_viewMat;
    prog->floatParam("maxSpriteRadius") = kMaxSpriteRadius;
    prog->vec3Param("logicalPixel") = Eigen::Vector3f(m_renderer.getPointWidth(), m_renderer.getPointHeight(),
                                                     m_renderer.getLogicalPixelAngularWidth());

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.smoothLines = true;

    auto samplesParam = prog->floatParam("calibratedSamples");
    auto sizeParam = prog->floatParam("size");
    auto brightnessParam = prog->floatParam("brightness");
    auto matrixParam = prog->mat4Param("m");
    for (const auto &obj : m_objects)
    {
        float brightness = 0.0f;
        float size = 0.0f;
        float calibratedSamples = 0.f;
        Eigen::Matrix4f m;
        Eigen::Matrix4f pr;
        int nPoints = 0;

        if (!getRenderInfo(obj, brightness, size, calibratedSamples, m, pr, nPoints))
            continue;

        if (calibratedSamples > 0.f)
            ps.blendFunc = { GL_ONE, GL_ONE };
        else
            ps.blendFunc = { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };
        m_renderer.setPipelineState(ps);
        prog->setMVPMatrices(pr, m_renderer.getModelViewMatrix());

        samplesParam = calibratedSamples;
        sizeParam = size;
        brightnessParam = brightness;
        matrixParam = m;

        m_renderData[obj.galaxy->getFormId()].vo.drawInstances(nPoints);
    }

    glActiveTexture(GL_TEXTURE0);
    m_objects.clear();
}

bool
GalaxyRenderer::getRenderInfo(const GalaxyRenderer::Object &obj, float &brightness, float &size, float &calibratedSamples, Eigen::Matrix4f &m, Eigen::Matrix4f &pr, int &nPoints) const
{
    const auto* galacticForm = GalacticFormManager::get()->getForm(obj.galaxy->getFormId());
    if (galacticForm == nullptr)
        return false;

    const bool calibrated = m_renderer.usesCalibratedLighting() && obj.galaxy->getAbsoluteMagnitude() != DSO_DEFAULT_ABS_MAGNITUDE;
    float distance = obj.offset.norm();
    float distanceToDSO = std::max(0.0f, distance - obj.galaxy->getRadius());
    float minimumFeatureSize = m_pixelSize * distanceToDSO;
    if (calibrated && distanceToDSO > 0.f)
    {
        // Use the same local pixel scale as projectedRadius before culling or fading.
        const auto& projection = m_renderer.getProjectionMatrix();
        Eigen::Vector3f eye = m_viewerOrientation * obj.offset;
        if (std::abs(projection(3, 3)) > 0.5f)
        {
            float sine = eye.head<2>().norm() / distance;
            float theta = std::atan2(sine, -eye.z() / distance);
            minimumFeatureSize *= std::numbers::pi_v<float> * 0.5f * (theta > 0.f ? std::sqrt(sine / theta) : 1.f);
        }
        else
        {
            Eigen::Vector2f limit = projection.diagonal().head<2>().cwiseInverse();
            Eigen::Vector2f slope = (eye.head<2>().cwiseAbs() / std::max(-eye.z(), obj.galaxy->getRadius())).cwiseMin(limit);
            minimumFeatureSize /= std::pow(1.f + slope.squaredNorm(), 0.75f);
        }
    }
    size = 2.0f * obj.galaxy->getRadius();
    if (size <= 0.f || size < minimumFeatureSize)
        return false;

    m = (
        Eigen::Translation3f(obj.offset) *
        Eigen::Affine3f(obj.galaxy->getOrientation().conjugate()) *
        Eigen::Scaling(galacticForm->scale * size)
    ).matrix();

    if (obj.nearZ != 0.0f && obj.farZ != 0.0f)
        m_renderer.buildProjectionMatrix(pr, obj.nearZ, obj.farZ, m_zoom);
    else
        pr = m_renderer.getProjectionMatrix();

    const auto &points = galacticForm->blobs;
    auto pointCount = static_cast<int>(static_cast<float>(points.size()) * std::clamp(obj.galaxy->getDetail(), 0.0f, 1.0f));
    float level = minimumFeatureSize > 0.f ? std::log(minimumFeatureSize / size) / std::log(kSpriteScaleFactor)
                                           : std::numeric_limits<float>::infinity();
    if (calibrated)
    {
        auto luminosity = engine::detail::globularLuminosity(obj.galaxy->getLogReferenceIrradiance());
        if (!luminosity || pointCount == 0)
            return false;

        // Center the continuous sample count on the old whole-level budget.
        calibratedSamples = std::min(std::exp2(std::max(0.f, level - 0.5f)), static_cast<float>(pointCount));
        nPoints = std::min(static_cast<int>(std::ceil(calibratedSamples)), static_cast<int>(points.size()));
        const auto& weights = m_renderData[obj.galaxy->getFormId()].cumulativeWeight;
        float last = calibratedSamples - static_cast<float>(nPoints - 1);
        float total = std::lerp(weights[nPoints - 1], weights[nPoints], last);
        if (total <= 0.f)
            return false;
        const auto* model = obj.galaxy->getGalaxyModel();
        // Fade the whole galaxy at the one-pixel cutoff, after normalization.
        float visibility = std::clamp(2.f * level, 0.f, 1.f);
        brightness = static_cast<float>(*luminosity * (model ? model->luminosityScale : 1.) / total) * visibility;
        return true;
    }

    brightness = obj.galaxy->getBrightnessCorrection(obj.offset) * obj.brightness;
    if (level < std::numeric_limits<decltype(pointCount)>::digits)
        pointCount = std::min(pointCount, 1 << static_cast<unsigned>(level));
    nPoints = pointCount;
    return true;
}

void
GalaxyRenderer::bindTextures()
{
    glActiveTexture(GL_TEXTURE0);
    if (m_galaxyTex == nullptr)
    {
        m_galaxyTex = ImageTexture::createProcedural(kGalaxyTextureSize,
                                                     kGalaxyTextureSize,
                                                     engine::PixelFormat::Luminance,
                                                     &galaxyTextureEval);
    }

    assert(m_galaxyTex != nullptr);
    m_galaxyTex->bind();

    // Texture creation binds on the active unit; preserve the galaxy mask on unit 0.
    glActiveTexture(GL_TEXTURE1);
    if (m_colorTex == nullptr)
    {
        // Color values are authored in sRGB; mark the texture accordingly so
        // GL linearizes them when the shader samples the colour lookup table.
        m_colorTex = ImageTexture::createProcedural(256, 1, engine::PixelFormat::sRGBA,
                                                    &colorTextureEval,
                                                    Texture::EdgeClamp,
                                                    Texture::NoMipMaps);
    }

    assert(m_colorTex != nullptr);
    m_colorTex->bind();
}

void
GalaxyRenderer::initializeGL(const CelestiaGLProgram *prog)
{
    struct GalaxyInstance
    {
        Eigen::Matrix<GLshort, 3, 1>  position;
        GLushort size;       // we scale blob by size=kSpriteScaleFactor**n
        GLubyte  colorIndex; // color index [0; 255]
        GLubyte  brightness; // blob brightness [0.0; 1.0] packed as normalized byte
    };

    if (m_initialized)
        return;

    m_initialized = true;

    constexpr std::array<GLubyte, 8> texCoords
    {
        0, 0, 255, 0, 0, 255, 255, 255,
    };

    auto texCoordBuffer = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                                             std::as_bytes(std::span{texCoords}));

    auto sizeLoc = prog->attribIndex("in_Size");
    auto colorLoc = prog->attribIndex("in_ColorIndex");
    auto brightnessLoc = prog->attribIndex("in_Brightness");

    const auto *gm = GalacticFormManager::get();
    std::vector<GalaxyInstance> glVertices;

    for (int count = gm->getCount(), id = 0; id < count; ++id)
    {
        const auto* form = gm->getForm(id);
        if (!form)
        {
            m_renderData.emplace_back(gl::VertexObject{});
            continue;
        }

        const auto &points = form->blobs;
        glVertices.reserve(points.size());
        std::vector<float> weights{ 0.f };
        weights.reserve(points.size() + 1);
        double sum = 0;

        float sizeFactor = std::numeric_limits<GLushort>::max();
        for (unsigned int i = 0, pow2 = 1; i < points.size(); ++i)
        {
            if ((i & pow2) != 0)
            {
                pow2 <<= 1;
                sizeFactor *= kSpriteScaleFactor;
            }

            GalaxyInstance& gi = glVertices.emplace_back();
            Eigen::Vector3f p = points[i].position * std::numeric_limits<GLshort>::max();
            gi.position   = p.cast<GLshort>();
            gi.size       = static_cast<GLushort>(sizeFactor);
            gi.colorIndex = points[i].colorIndex;
            gi.brightness = points[i].brightness;
            // Match the shader's integrated light, not just peak brightness.
            float radius = gi.size / 65535.f;
            float extent = std::min(radius, kMaxSpriteRadius);
            sum += gi.brightness / 255.0 * extent * extent / std::max(1.f, 2.f * radius / kMaxSpriteRadius);
            weights.push_back(static_cast<float>(sum));
        }

        auto bo = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                                     std::as_bytes(std::span{glVertices}));

        gl::VertexObject vo(gl::VertexObject::Primitive::TriangleStrip);
        vo.setCount(4);

        vo.addInstanceBuffer(bo, CelestiaGLProgram::VertexCoordAttributeIndex,
                             3, gl::VertexObject::DataType::Short,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, position));
        vo.addInstanceBuffer(bo, sizeLoc, 1, gl::VertexObject::DataType::UnsignedShort,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, size));
        vo.addInstanceBuffer(bo, colorLoc, 1, gl::VertexObject::DataType::UnsignedByte,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, colorIndex));
        vo.addInstanceBuffer(bo, brightnessLoc, 1, gl::VertexObject::DataType::UnsignedByte,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, brightness));
        vo.addVertexBuffer(texCoordBuffer, CelestiaGLProgram::TextureCoord0AttributeIndex,
                           2, gl::VertexObject::DataType::UnsignedByte,
                           true);

        m_renderData.emplace_back(std::move(vo));
        m_renderData.back().cumulativeWeight = std::move(weights);
        glVertices.clear();
    }
}

} // namespace celestia::render
