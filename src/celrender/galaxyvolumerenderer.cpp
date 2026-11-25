// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxyvolumerenderer.h"

#include <Eigen/Geometry>
#include <algorithm>
#include <array>
#include <celastro/astro.h>
#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/galaxylight.h>
#include <celengine/projectionmode.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celrender/gl/buffer.h>
#include <celutil/logger.h>
#include <cmath>
#include <limits>
#include <span>

namespace celestia::render
{

struct GalaxyVolumeRenderer::Volume
{
    Volume(const engine::GalacticForm &form, GalaxyType type, bool custom) :
        light(form, type, custom)
    {
    }
    ~Volume()
    {
        if (texture != 0)
            glDeleteTextures(1, &texture);
    }

    void bind()
    {
        GLenum target = light.isSeparableDisk() ? GL_TEXTURE_2D : GL_TEXTURE_3D;
        glActiveTexture(light.isSeparableDisk() ? GL_TEXTURE1 : GL_TEXTURE0);
        if (texture == 0)
        {
            glGenTextures(1, &texture);
            glBindTexture(target, texture);
            glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (light.isSeparableDisk())
                glTexImage2D(
                    target,
                    0,
                    GL_RGBA16F,
                    light.size().x(),
                    light.size().z(),
                    0,
                    GL_RGBA,
                    GL_FLOAT,
                    light.data().data());
            else
            {
                glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
                glTexImage3D(
                    target,
                    0,
                    GL_RGBA16F,
                    light.size().x(),
                    light.size().y(),
                    light.size().z(),
                    0,
                    GL_RGBA,
                    GL_FLOAT,
                    light.data().data());
            }
        }
        else
            glBindTexture(target, texture);
        glActiveTexture(GL_TEXTURE0);
    }

    engine::GalaxyLightModel light;
    GLuint                   texture{ 0 };
    std::uint64_t            lastUse{ 0 };
};

struct GalaxyVolumeRenderer::Reference
{
    Eigen::Vector3f direction{ Eigen::Vector3f::Zero() };
    int             model{ -1 };
    float           light{ 1 };
};

GalaxyVolumeRenderer::GalaxyVolumeRenderer(Renderer &r) : renderer(r)
{
}
GalaxyVolumeRenderer::~GalaxyVolumeRenderer() = default;

void
GalaxyVolumeRenderer::render(
    const Galaxy          &galaxy,
    const Eigen::Vector3f &offset,
    const Eigen::Matrix4f &projection,
    float                  pixelSize)
{
    float radius     = galaxy.getRadius();
    auto  luminosity = engine::detail::globularLuminosity(galaxy.getLogReferenceIrradiance());
    if (!luminosity.has_value() || !std::isfinite(radius) || radius <= 0 || !offset.allFinite()
        || !std::isfinite(pixelSize) || pixelSize <= 0)
    {
        util::GetLogger()->error(
            "Invalid galaxy luminosity, radius, or observer for calibrated rendering\n");
        return;
    }
    const auto *form = engine::GalacticFormManager::get()->getForm(galaxy.getFormId());
    if (form == nullptr)
        return;

    auto *program = renderer.getShaderManager().getShader(StaticShader::GalaxyVolume);
    if (program == nullptr)
        return;
    if (quad.count() == 0)
    {
        constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
        auto                 buffer = gl::Buffer::create(
            gl::Buffer::TargetHint::Array,
            std::as_bytes(std::span{ vertices }));
        quad = gl::VertexObject(gl::VertexObject::Primitive::TriangleStrip);
        quad.addVertexBuffer(
                buffer,
                CelestiaGLProgram::VertexCoordAttributeIndex,
                2,
                gl::VertexObject::DataType::Float,
                false)
            .setCount(4);
    }

    bool custom     = galaxy.getFormId() > static_cast<int>(GalaxyType::E7);
    bool elliptical = galaxy.getGalaxyType() >= GalaxyType::E0 && !custom;
    int  formId     = elliptical ? static_cast<int>(GalaxyType::E0) : galaxy.getFormId();
    int  key        = formId * 16
              + (elliptical ? static_cast<int>(GalaxyType::E0) :
                              static_cast<int>(galaxy.getGalaxyType()));
    auto &volume = volumes[key];
    if (!volume)
        volume = std::make_unique<Volume>(*form, galaxy.getGalaxyType(), custom);
    volume->lastUse = ++lastUse;
    // Reserve room for both CPU coefficients and their FP16 GPU copy.
    constexpr std::size_t cacheBudget = 96 * 1024 * 1024;
    std::size_t           cachedBytes = 0;
    for (const auto &entry : volumes)
        cachedBytes += entry.second->light.data().size() * (sizeof(Eigen::Vector4f) + 8);
    while (cachedBytes > cacheBudget)
    {
        auto oldest = volumes.end();
        for (auto it = volumes.begin(); it != volumes.end(); ++it)
            if (it->first != key
                && (oldest == volumes.end() || it->second->lastUse < oldest->second->lastUse))
                oldest = it;
        if (oldest == volumes.end())
            break;
        cachedBytes -= oldest->second->light.data().size() * (sizeof(Eigen::Vector4f) + 8);
        volumes.erase(oldest);
    }
    auto &model = volume->light;
    if (model.color().y() == 0)
        return;
    Eigen::Matrix3f worldToGalaxy = galaxy.getOrientation().toRotationMatrix();
    Eigen::Matrix3f eyeToWorld    = renderer.getModelViewMatrix().topLeftCorner<3, 3>().transpose();
    Eigen::Vector3d eyeCenter
        = eyeToWorld.transpose().cast<double>() * offset.cast<double>() / radius;
    Eigen::Vector3f axes        = engine::galaxyLightAxes(galaxy.getGalaxyType(), custom);
    Eigen::Matrix3f eyeToGalaxy = axes.cwiseInverse().asDiagonal() * worldToGalaxy * eyeToWorld;
    Eigen::Vector3d referencePosition = -worldToGalaxy.cast<double>() * galaxy.getPosition();
    Eigen::Vector3f referenceDirection;
    if (referencePosition.squaredNorm() == 0)
        referenceDirection = Eigen::Vector3f::UnitY();
    else
        referenceDirection = referencePosition.normalized().cast<float>();
    Eigen::Vector3f viewDirection;
    double          distance = offset.cast<double>().norm();
    if (distance == 0)
        viewDirection = referenceDirection;
    else
        viewDirection
            = (-worldToGalaxy.cast<double>() * offset.cast<double>() / distance).cast<float>();

    float dpi = renderer.getScaleFactor();
    float angularPixels
        = distance > radius ? static_cast<float>(radius / (pixelSize * distance)) : 1e6f;
    float t              = std::clamp((angularPixels / std::max(1.0f, dpi) - 4) / 4, 0.0f, 1.0f);
    float volumeWeight   = t * t * (3 - 2 * t);
    float referenceLight = 1;
    if (volumeWeight > 0 && model.hasExtinction())
    {
        auto &reference = references[&galaxy];
        if (!reference)
            reference = std::make_unique<Reference>();
        if (reference->model != key || !reference->direction.isApprox(referenceDirection, 1e-6f))
        {
            reference->light     = model.projectedLight(referenceDirection).y();
            reference->direction = referenceDirection;
            reference->model     = key;
        }
        referenceLight = reference->light;
    }
    if (!(referenceLight > 0) || !std::isfinite(referenceLight))
    {
        util::GetLogger()->error("Invalid galaxy reference-view transmission\n");
        return;
    }

    std::array<int, 4> viewport;
    renderer.getViewport(viewport);
    bool            fisheye     = std::abs(projection(3, 3)) > .5f;
    bool            planeOrigin = !fisheye && eyeCenter.z() < -4;
    Eigen::Vector3f camera      = Eigen::Vector3f::Zero();
    if (!planeOrigin && volumeWeight > 0)
        camera = (-worldToGalaxy * offset / radius).cwiseQuotient(axes);
    Eigen::Vector2f rayCenter = Eigen::Vector2f::Zero();
    if (planeOrigin)
        rayCenter = (eyeCenter.head<2>().array() / -eyeCenter.z()
                         * Eigen::Array2d(projection(0, 0), projection(1, 1))
                     - Eigen::Array2d(projection(0, 2), projection(1, 2)))
                        .matrix()
                        .cast<float>();
    Eigen::Vector4f rect(-1, -1, 1, 1);
    Eigen::Vector3f center;
    bool            projected = renderer.getProjectionMode()->project(
        offset,
        renderer.getModelViewMatrix(),
        projection,
        projection * renderer.getModelViewMatrix(),
        viewport,
        center);
    if (volumeWeight == 0 && !projected)
        return;
    Eigen::Vector2f pointCenter = projected ? center.head<2>().eval() : Eigen::Vector2f::Zero();
    float           pointSigma  = 1.2f * std::max(1.0f, dpi);
    if (volumeWeight < 1 && projected)
    {
        Eigen::Vector2f lower = (pointCenter - Eigen::Vector2f(viewport[0], viewport[1])
                                 - Eigen::Vector2f::Constant(4 * pointSigma))
                                        .cwiseQuotient(Eigen::Vector2f(viewport[2], viewport[3]))
                                    * 2
                                - Eigen::Vector2f::Ones();
        Eigen::Vector2f upper = (pointCenter - Eigen::Vector2f(viewport[0], viewport[1])
                                 + Eigen::Vector2f::Constant(4 * pointSigma))
                                        .cwiseQuotient(Eigen::Vector2f(viewport[2], viewport[3]))
                                    * 2
                                - Eigen::Vector2f::Ones();
        rect << lower, upper;
    }
    if (volumeWeight > 0)
    {
        Eigen::Vector2f lower   = Eigen::Vector2f::Constant(std::numeric_limits<float>::max());
        Eigen::Vector2f upper   = -lower;
        bool            clipped = fisheye;
        for (int corner = 0; corner < 8 && !clipped; ++corner)
        {
            Eigen::Vector3f local(
                (corner & 1) ? 1 : -1,
                (corner & 2) ? 1 : -1,
                (corner & 4) ? 1 : -1);
            Eigen::Vector3d eye
                = eyeCenter
                  + (eyeToWorld.transpose() * worldToGalaxy.transpose()).cast<double>()
                        * local.cwiseProduct(model.bounds()).cwiseProduct(axes).cast<double>();
            Eigen::Vector4d clip = projection.cast<double>() * eye.homogeneous();
            if (clip.w() <= 0)
                clipped = true;
            else
            {
                Eigen::Vector2f ndc = (clip.head<2>() / clip.w()).cast<float>();
                lower               = lower.cwiseMin(ndc);
                upper               = upper.cwiseMax(ndc);
            }
        }
        if (clipped)
            rect = Eigen::Vector4f(-1, -1, 1, 1);
        else if (volumeWeight == 1)
            rect << lower, upper;
        else
        {
            rect.head<2>() = rect.head<2>().cwiseMin(lower);
            rect.tail<2>() = rect.tail<2>().cwiseMax(upper);
        }
    }
    rect = rect.cwiseMax(-1).cwiseMin(1);
    if (rect.x() >= rect.z() || rect.y() >= rect.w())
        return;

    Eigen::Vector3f pointFlux = Eigen::Vector3f::Zero();
    if (volumeWeight < 1 && distance > 0 && projected)
    {
        Eigen::Vector3f distant   = model.distantLight(viewDirection);
        float           reference = model.distantLight(referenceDirection).y();
        pointFlux
            = distant
              * static_cast<float>(
                  *luminosity / (static_cast<double>(distance) * distance * reference) * dpi * dpi);
    }
    double radiance
        = *luminosity / (static_cast<double>(radius) * radius * axes.prod() * referenceLight);
    if (!std::isfinite(radiance) || radiance > std::numeric_limits<float>::max()
        || !pointFlux.allFinite())
    {
        util::GetLogger()->error("Unrepresentable galaxy radiance\n");
        return;
    }
    if (volumeWeight == 0)
    {
        points.push_back(
            { rect.x(),
              rect.y(),
              rect.z(),
              rect.w(),
              pointCenter.x(),
              pointCenter.y(),
              pointFlux.x(),
              pointFlux.y(),
              pointFlux.z() });
        return;
    }

    Renderer::PipelineState state;
    state.blending  = true;
    state.blendFunc = { GL_ONE, GL_ONE };
    renderer.setPipelineState(state);
    glActiveTexture(GL_TEXTURE0);
    if (volumeWeight > 0 && !model.isAnalytic())
        volume->bind();
    program->use();
    program->intParam("pointBatch")        = 0;
    program->vec4Param("screenRect")       = rect;
    program->samplerParam("galaxyVolume")  = 0;
    program->samplerParam("galaxySurface") = 1;
    program->intParam("separableDisk")     = model.isSeparableDisk() ? 1 : 0;
    program->vec3Param("diskScaleHeights") = model.diskScaleHeights();
    // Approximate a V=11 catalog using a broad giant/dwarf luminosity function.
    program->floatParam("stellarCompletenessDistance")
        = form->isMilkyWay && util::is_set(renderer.getRenderFlags(), RenderFlags::ShowStars) ?
              static_cast<float>(astro::parsecsToLightYears(std::pow(10.0, 3.2)) / radius) :
              0;
    program->vec2Param("diskBulgeCoefficients") = model.diskBulgeCoefficients();
    program->intParam("analyticElliptical")     = model.isAnalytic() ? 1 : 0;
    program->vec3Param("ellipticalSigma")
        = Eigen::Map<const Eigen::Vector3f>(engine::GalaxyLightModel::EllipticalSigma.data());
    program->vec3Param("ellipticalCoefficients")
        = engine::GalaxyLightModel::ellipticalCoefficients();
    program->vec3Param("ellipticalColor") = model.color();
    program->vec3Param("cameraGalaxy")    = camera;
    program->mat3Param("eyeToGalaxy")     = eyeToGalaxy;
    program->vec3Param("volumeBounds")    = model.bounds();
    Eigen::Vector3f samplingSize          = model.size().cast<float>();
    if (model.isSeparableDisk())
        samplingSize.y() = 96;
    program->vec3Param("volumeSize") = samplingSize;
    program->vec4Param("viewport")
        = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
    program->vec2Param("projectionScale")   = Eigen::Vector2f(projection(0, 0), projection(1, 1));
    program->vec2Param("projectionOffset")  = Eigen::Vector2f(projection(0, 2), projection(1, 2));
    program->intParam("fisheye")            = fisheye ? 1 : 0;
    program->intParam("planeOrigin")        = planeOrigin ? 1 : 0;
    program->vec2Param("rayCenter")         = rayCenter;
    program->floatParam("planeDistance")    = static_cast<float>(-eyeCenter.z());
    program->floatParam("radianceScale")    = static_cast<float>(radiance);
    program->floatParam("logicalPixelArea") = dpi * dpi;
    program->floatParam("volumeWeight")     = volumeWeight;
    program->floatParam("visualGain")       = 1 + 4 * Galaxy::getLightGain();
    program->floatParam("pointSigma")       = pointSigma;
    program->vec2Param("pointCenter")       = pointCenter;
    program->vec3Param("pointFlux")         = pointFlux;
    float featureScale                      = model.isAnalytic() ? .045f : .015f;
    if (model.isSeparableDisk())
        featureScale = std::min(
            featureScale,
            std::max(model.diskScaleHeights().z(), featureScale * std::abs(viewDirection.y())));
    float feature = featureScale * axes.minCoeff() * angularPixels;
    program->intParam("samplingGrid")
        = static_cast<int>(std::clamp(std::ceil(.65f / feature), 1.0f, 16.0f));
    program->intParam("maxSteps")
        = static_cast<int>(64 + 64 * std::clamp(galaxy.getDetail(), 0.0f, 1.0f));
    quad.draw();
}

void
GalaxyVolumeRenderer::flush()
{
    if (points.empty())
        return;
    auto *program = renderer.getShaderManager().getShader(StaticShader::GalaxyVolume);
    if (program == nullptr)
    {
        points.clear();
        return;
    }
    if (!pointBuffer)
    {
        pointBuffer          = gl::Buffer::create(gl::Buffer::TargetHint::Array);
        constexpr int stride = sizeof(std::array<float, 9>);
        quad.addInstanceBuffer(
            pointBuffer,
            1,
            4,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            0);
        quad.addInstanceBuffer(
            pointBuffer,
            2,
            2,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            4 * sizeof(float));
        quad.addInstanceBuffer(
            pointBuffer,
            3,
            3,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            6 * sizeof(float));
    }
    pointBuffer->setData(std::as_bytes(std::span{ points }), gl::Buffer::BufferUsage::StreamDraw);
    Renderer::PipelineState state;
    state.blending  = true;
    state.blendFunc = { GL_ONE, GL_ONE };
    renderer.setPipelineState(state);
    program->use();
    program->intParam("pointBatch")        = 1;
    program->samplerParam("galaxyVolume")  = 0;
    program->samplerParam("galaxySurface") = 1;
    program->floatParam("volumeWeight")    = 0;
    program->floatParam("visualGain")      = 1 + 4 * Galaxy::getLightGain();
    program->floatParam("pointSigma")      = 1.2f * std::max(1.0f, renderer.getScaleFactor());
    quad.drawInstances(static_cast<GLsizei>(points.size()));
    points.clear();
}

} // namespace celestia::render
