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

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>

#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celengine/texture.h>
#include <celmath/geomutil.h>
#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/vertexobject.h>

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
    explicit RenderData(gpu::VertexObject &&vo) :
        vo(std::move(vo))
    {
    }

    gpu::VertexObject vo;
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
    m_objects.clear();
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

bool
GalaxyRenderer::prepareSprites(engine::ResourceSystem& system, gpu::RenderPassEncoder* pass)
{
    if (pass && !pass->target())
        return !m_objects.empty();

    bool drawVolumes = !m_objects.empty() && m_renderer.usesVolumetricGalaxies();
    if (drawVolumes)
    {
        m_volumeRenderer->begin(pass);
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
    return !m_objects.empty();
}

void
GalaxyRenderer::renderSprites(gpu::RenderPassEncoder& pass)
{
    CelestiaGLProgram *prog = m_renderer.getShaderManager().getShader(StaticShader::Galaxy);
    if (prog == nullptr)
        return;

    initialize();
    auto& device = m_renderer.device();
    const bool recorded = device.requiresExplicitPasses();
    std::size_t stride = 0;
    if (recorded)
    {
        const auto alignment = device.uniformBufferOffsetAlignment();
        stride = (sizeof(GalaxyParams) + alignment - 1) / alignment * alignment;
        if (m_objects.size() > m_uniformCapacity)
        {
            m_uniformCapacity = std::max(2 * m_uniformCapacity, m_objects.size());
            m_uniform = device.createBuffer(gpu::Buffer::Type::Uniform, stride * m_uniformCapacity, gpu::Buffer::Usage::Stream);
        }
    }
    std::size_t offset = 0;
    const auto* mask = m_galaxyTex->getTile(0, 0, 0).texture;
    const auto* colors = m_colorTex->getTile(0, 0, 0).texture;
    if (!mask || !colors || (recorded && !m_uniform) || !m_galaxySampler || !m_colorSampler)
        return;

    GalaxyParams params;
    params.modelView = m_renderer.getModelViewMatrix();
    params.viewAxis.head<3>() = m_viewMat.col(2);
    params.viewAxis.w() = m_renderer.getShaderManager().fisheyeEnabled() ? 1.f : 0.f;
    params.pixelWidth = m_renderer.getPointWidth();
    params.pixelHeight = m_renderer.getPointHeight();
    params.angularWidth = m_renderer.getLogicalPixelAngularWidth();
    params.maxSpriteRadius = kMaxSpriteRadius;
    params.cameraExposure = m_renderer.getEffectiveCameraExposure();
    const bool transparent = m_renderer.getTransparentBackground();
    Mat4ShaderParameter transform;
    FloatShaderParameter size, brightness, calibratedSamples;
    const gpu::RenderPipeline* active = nullptr;
    for (const auto &obj : m_objects)
    {
        int nPoints = 0;

        if (!getRenderInfo(obj, params, nPoints))
            continue;

        auto& vertices = m_renderData[obj.galaxy->getFormId()].vo;
        const bool calibrated = params.calibratedSamples > 0.f;
        auto& pipeline = calibrated ? m_additivePipeline : m_alphaPipeline;
        if (!pipeline || pipeline->target != pass.targetLayout() || pipeline->transparentBackground != transparent)
        {
            const auto blend = calibrated ? gpu::Blend::Additive : gpu::Blend::Alpha;
            pipeline = m_renderer.device().createRenderPipeline({
                prog->shaderProgram(), vertices.layout(), pass.targetLayout(), { .blend = blend }, transparent });
        }
        if (!pipeline)
            return;
        if (active != pipeline.get())
        {
            if (!prog->bindPipeline(pass, *pipeline) || !pass.setTexture(0, *mask, *m_galaxySampler) ||
                !pass.setTexture(1, *colors, *m_colorSampler))
                return;
            if (!recorded && !active)
            {
                prog->vec4Param("viewAxis") = params.viewAxis;
                prog->vec3Param("logicalPixel") = Eigen::Vector3f(params.pixelWidth, params.pixelHeight, params.angularWidth);
                prog->floatParam("maxSpriteRadius") = params.maxSpriteRadius;
                transform = prog->mat4Param("m");
                size = prog->floatParam("size");
                brightness = prog->floatParam("brightness");
                calibratedSamples = prog->floatParam("calibratedSamples");
            }
            active = pipeline.get();
        }
        if (recorded)
        {
            params.mvp = params.projection * params.modelView;
            m_uniform->setSubData(offset, std::as_bytes(std::span{ &params, 1 }));
            if (!pass.setUniformBuffer(GalaxyParams::Slot, *m_uniform, offset))
                continue;
            offset += stride;
        }
        else
        {
            prog->setMVPMatrices(params.projection, params.modelView);
            transform = params.transform;
            size = params.size;
            brightness = params.brightness;
            calibratedSamples = params.calibratedSamples;
        }
        static_cast<void>(pass.draw(vertices, nPoints));
    }
}

bool
GalaxyRenderer::getRenderInfo(const Object &obj, GalaxyParams& params, int &nPoints) const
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
    const float size = 2.0f * obj.galaxy->getRadius();
    if (size <= 0.f || size < minimumFeatureSize)
        return false;

    params.size = size;
    params.transform = (
        Eigen::Translation3f(obj.offset) *
        Eigen::Affine3f(obj.galaxy->getOrientation().conjugate()) *
        Eigen::Scaling(galacticForm->scale * size)
    ).matrix();

    if (obj.nearZ != 0.0f && obj.farZ != 0.0f)
    {
        Eigen::Matrix4f projection;
        m_renderer.buildProjectionMatrix(projection, obj.nearZ, obj.farZ, m_zoom);
        params.projection = projection;
    }
    else
    {
        params.projection = m_renderer.getProjectionMatrix();
    }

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
        const float calibratedSamples = std::min(std::exp2(std::max(0.f, level - 0.5f)), static_cast<float>(pointCount));
        params.calibratedSamples = calibratedSamples;
        nPoints = std::min(static_cast<int>(std::ceil(calibratedSamples)), static_cast<int>(points.size()));
        const auto& weights = m_renderData[obj.galaxy->getFormId()].cumulativeWeight;
        float last = calibratedSamples - static_cast<float>(nPoints - 1);
        float total = std::lerp(weights[nPoints - 1], weights[nPoints], last);
        if (total <= 0.f)
            return false;
        const auto* model = obj.galaxy->getGalaxyModel();
        // Fade the whole galaxy at the one-pixel cutoff, after normalization.
        float visibility = std::clamp(2.f * level, 0.f, 1.f);
        params.brightness = static_cast<float>(*luminosity * (model ? model->luminosityScale : 1.) / total) * visibility;
        return true;
    }

    params.calibratedSamples = 0.f;
    params.brightness = obj.galaxy->getBrightnessCorrection(obj.offset) * obj.brightness;
    if (level < std::numeric_limits<decltype(pointCount)>::digits)
        pointCount = std::min(pointCount, 1 << static_cast<unsigned>(level));
    nPoints = pointCount;
    return true;
}

void
GalaxyRenderer::initialize()
{
    struct GalaxyInstance
    {
        Eigen::Matrix<std::int16_t, 4, 1> position;
        std::uint16_t size, colorIndex, brightness, padding;
    };

    if (m_initialized)
        return;

    m_initialized = true;

    auto& device = m_renderer.device();
    m_galaxyTex = ImageTexture::createProcedural(device, kGalaxyTextureSize, kGalaxyTextureSize,
                                                 engine::PixelFormat::R8, &galaxyTextureEval);
    // The color lookup table is authored in sRGB.
    m_colorTex = ImageTexture::createProcedural(device, 256, 1, engine::PixelFormat::sRGBA,
                                                &colorTextureEval, Texture::EdgeClamp, Texture::NoMipMaps);
    gpu::Sampler sampler{ .wrapS = Texture::EdgeClamp, .wrapT = Texture::EdgeClamp,
                          .anisotropy = engine::GetTextureAnisotropy() };
    m_galaxySampler = device.createSampler(sampler);
    sampler.mipFilter = gpu::Sampler::MipFilter::None;
    if (device.requiresExplicitPasses())
        sampler.anisotropy = 1;
    m_colorSampler = device.createSampler(sampler);

    constexpr std::array<float, 8> texCoords
    {
        0, 0, 1, 0, 0, 1, 1, 1,
    };

    auto texCoordBuffer = m_renderer.device().createBuffer(gpu::Buffer::Type::Vertex,
                                                           std::as_bytes(std::span{texCoords}));

    const auto *gm = GalacticFormManager::get();
    std::vector<GalaxyInstance> glVertices;

    for (int count = gm->getCount(), id = 0; id < count; ++id)
    {
        const auto* form = gm->getForm(id);
        if (!form)
        {
            m_renderData.emplace_back(gpu::VertexObject{});
            continue;
        }

        const auto &points = form->blobs;
        glVertices.reserve(points.size());
        std::vector<float> weights{ 0.f };
        weights.reserve(points.size() + 1);
        double sum = 0;

        float sizeFactor = std::numeric_limits<std::uint16_t>::max();
        for (unsigned int i = 0, pow2 = 1; i < points.size(); ++i)
        {
            if ((i & pow2) != 0)
            {
                pow2 <<= 1;
                sizeFactor *= kSpriteScaleFactor;
            }

            GalaxyInstance& gi = glVertices.emplace_back();
            Eigen::Vector3f p = points[i].position * std::numeric_limits<std::int16_t>::max();
            gi.position.head<3>() = p.cast<std::int16_t>();
            gi.position.w() = std::numeric_limits<std::int16_t>::max();
            gi.size       = static_cast<std::uint16_t>(sizeFactor);
            // Replicate each byte to preserve its normalized value in 16 bits.
            gi.colorIndex = points[i].colorIndex * 257;
            gi.brightness = points[i].brightness * 257;
            // Match the shader's integrated light, not just peak brightness.
            float radius = gi.size / 65535.f;
            float extent = std::min(radius, kMaxSpriteRadius);
            sum += points[i].brightness / 255.0 * extent * extent / std::max(1.f, 2.f * radius / kMaxSpriteRadius);
            weights.push_back(static_cast<float>(sum));
        }

        auto bo = m_renderer.device().createBuffer(gpu::Buffer::Type::Vertex,
                                                   std::as_bytes(std::span{glVertices}));

        auto vo = m_renderer.device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
        vo.setCount(4);

        vo.addInstanceBuffer(bo, CelestiaGLProgram::VertexCoordAttributeIndex,
                             4, gpu::VertexObject::DataType::Short,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, position));
        vo.addInstanceBuffer(bo, CelestiaGLProgram::ColorAttributeIndex, 4, gpu::VertexObject::DataType::UnsignedShort,
                             true, sizeof(GalaxyInstance), offsetof(GalaxyInstance, size));
        vo.addVertexBuffer(texCoordBuffer, CelestiaGLProgram::TextureCoord0AttributeIndex,
                           2, gpu::VertexObject::DataType::Float);

        m_renderData.emplace_back(std::move(vo));
        m_renderData.back().cumulativeWeight = std::move(weights);
        glVertices.clear();
    }
}

} // namespace celestia::render
