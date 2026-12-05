// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "bodyparameters.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/atmosphere.h>
#include <celengine/observer.h>
#include <celengine/lightenv.h>
#include <celengine/star.h>
#include <celmath/geomutil.h>
#include <celrender/ringfilter.h>

#include "rendertarget.h"
#include "texturecache.h"
#include "texture.h"

namespace celestia::render::webgpu
{

const ::Surface& bodySurface(const Observer& observer, const Body& body)
{
    if (observer.getDisplayedSurface().empty())
        return body.getSurface();
    const auto* alternate = GetBodyFeaturesManager()->getAlternateSurface(&body, observer.getDisplayedSurface());
    return alternate == nullptr ? body.getSurface() : *alternate;
}

bool
ringShadowParameters(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                       TextureCache& textures, const RenderTarget& target,
                       const EllipsoidRenderer::DepthInterval& interval, LitMeshPipeline::Parameters& parameters,
                       LitMeshPipeline::Maps& maps, std::string& error)
{
    const auto* caster = &body;
    const auto* features = GetBodyFeaturesManager();
    const auto* rings = features->getRings(caster);
    if (rings == nullptr)
    {
        auto* system = body.getSystem();
        caster = system == nullptr ? nullptr : system->getPrimaryBody();
        if (caster == nullptr)
            return true;
        rings = features->getRings(caster);
    }
    if (rings == nullptr || rings->texture == util::TextureHandle::Invalid)
        return true;
    auto radius = body.getRadius();
    Eigen::Matrix3f rotation = (caster->getOrientation(observer.getTime()) *
        observer.getOrientation().conjugate()).cast<float>().toRotationMatrix();
    Eigen::Vector3f origin = (caster->getOrientation(observer.getTime()) *
        observer.getPosition().offsetFromKm(caster->getPosition(observer.getTime())) / radius).cast<float>();
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform.topLeftCorner<3, 3>() = rotation;
    transform.topRightCorner<3, 1>() = origin;
    auto& shadow = parameters.ringShadow;
    std::copy_n(transform.data(), 16, shadow.ringFromSpace.begin());
    shadow.geometry = { rings->innerRadius / radius, rings->outerRadius / radius, 1, 0 };
    Eigen::Vector3f light = rotation * Eigen::Vector3f(parameters.lightDirection.data());
    shadow.light = { light.x(), light.y(), light.z(), 0 };
    auto receiverPosition = body.getPosition(observer.getTime());
    Eigen::Vector3d center = caster->getOrientation(observer.getTime()) *
        caster->getPosition(observer.getTime()).offsetFromKm(receiverPosition);
    float centerDistance = center.norm();
    float altitude = observer.getPosition().offsetFromKm(receiverPosition).norm() - radius;
    float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
    float pixelDistance = std::max(static_cast<float>(interval.nearPlaneKm), altitude) * pixelSize;
    auto footprint = [&](float cosine, float apparentSize)
    {
        float projectedWidth = std::abs(cosine) * (rings->outerRadius - rings->innerRadius);
        float ringDistance = rings->innerRadius;
        if (std::abs(cosine) < 0.99999f && cosine != 0)
            ringDistance = std::abs(center.y() / cosine);
        if (centerDistance < rings->innerRadius)
            ringDistance = std::max(ringDistance, rings->innerRadius - centerDistance);
        return render::ringShadowTextureFootprint(projectedWidth, projectedWidth / pixelDistance,
                                                  ringDistance, apparentSize);
    };
    shadow.geometry[3] = footprint(light.y(), parameters.lightApparentSize);
    for (unsigned int i = 0; i < parameters.additionalLightCount; ++i)
    {
        auto& source = parameters.additionalLights[i];
        source.rings = shadow;
        light = rotation * Eigen::Vector3f(source.direction.data());
        source.rings.light = { light.x(), light.y(), light.z(), 0 };
        source.rings.geometry[3] = footprint(light.y(), source.direction[3]);
    }
    if (!shadow.valid())
    {
        error = "Invalid WebGPU ring shadow radii or transform.";
        return false;
    }
    maps.ringShadow = textures.find(paths, rings->texture, true, error, true);
    if (maps.ringShadow != nullptr && maps.ringShadow->pending())
    {
        shadow.geometry[2] = 0;
        for (unsigned int i = 0; i < parameters.additionalLightCount; ++i)
            parameters.additionalLights[i].rings.geometry[2] = 0;
        maps.ringShadow = nullptr;
        return true;
    }
    if (maps.ringShadow != nullptr && maps.ringShadow->virtualMapping() != nullptr)
    {
        float minimumFootprint = shadow.geometry[3];
        for (unsigned int i = 0; i < parameters.additionalLightCount; ++i)
            minimumFootprint = std::min(minimumFootprint, parameters.additionalLights[i].rings.geometry[3]);
        auto pixels = static_cast<unsigned int>(std::min(std::ceil(1.0 / minimumFootprint),
            static_cast<double>(std::numeric_limits<unsigned int>::max())));
        if (!textures.prepareRegion(*maps.ringShadow, { 0, 0, 1, 0 }, std::max(pixels, 1u), 1, error))
            return false;
    }
    return maps.ringShadow != nullptr;
}

namespace
{

void
eclipseParametersForLight(const Observer& observer, const Body& receiver,
                          const UniversalCoord& position, std::span<const BodyPosition> casters,
                          const Eigen::Vector3d& lightPosition, double sunSize, EclipseShadows& result)
{
    result = {};
    if (!std::isfinite(sunSize) || sunSize <= 0 || receiver.getRadius() <= 0)
        return;
    double receiverRadius = receiver.getRadius();
    std::size_t count = 0;
    for (const auto& state : casters)
    {
        const auto* caster = state.body;
        if (caster == &receiver || !caster->isEllipsoid() ||
            caster->getRadius() < receiverRadius * 0.005)
            continue;
        Eigen::Vector3d relative = state.position.offsetFromKm(position);
        double distance = relative.norm() - receiverRadius;
        if (distance <= 0 || !std::isfinite(distance))
            continue;
        double casterSize = caster->getRadius() / distance;
        double penumbra = (1 + sunSize / casterSize) * caster->getRadius();
        Eigen::Vector3d direction = (relative - lightPosition).normalized();
        if (!direction.allFinite() || direction.dot(-relative) <= 0 ||
            relative.cross(direction).norm() >= receiver.getCullingRadius() + penumbra)
            continue;
        double umbra = caster->getRadius() * (casterSize - sunSize) / casterSize;
        double depth = std::min(1.0, (casterSize / sunSize) * (casterSize / sunSize));
        if (depth <= 1.0 / 256.0)
            continue;
        Eigen::Vector3f viewDirection = (observer.getOrientation() * direction).cast<float>();
        Eigen::Vector3f u = viewDirection.unitOrthogonal();
        Eigen::Vector3f v = u.cross(viewDirection);
        Eigen::Vector3f center = (observer.getOrientation() *
            state.position.offsetFromKm(observer.getPosition()) /
            receiverRadius).cast<float>();
        Eigen::Vector3f s = u * static_cast<float>(0.5 * receiverRadius / penumbra);
        Eigen::Vector3f t = v * static_cast<float>(0.5 * receiverRadius / penumbra);
        auto& shadow = result.shadows[count++];
        shadow.texGenS = { s.x(), s.y(), s.z(), 0.5f - s.dot(center) };
        shadow.texGenT = { t.x(), t.y(), t.z(), 0.5f - t.dot(center) };
        shadow.falloffDepth = { static_cast<float>(-depth / std::max(0.001, 1.0 - std::abs(umbra / penumbra))),
                                static_cast<float>(depth), 0, 0 };
        if (count == result.shadows.size())
            break;
    }
}

} // namespace

void
eclipseParameters(const Observer& observer, const Body& receiver, std::span<const Body* const> casters,
                    EclipseShadows& result)
{
    result = {};
    const auto* system = receiver.getSystem();
    const auto* star = system == nullptr ? nullptr : system->getStar();
    if (star == nullptr)
        return;
    auto position = receiver.getPosition(observer.getTime());
    Eigen::Vector3d light = star->getPosition(observer.getTime()).offsetFromKm(position);
    std::vector<BodyPosition> positions;
    positions.reserve(casters.size());
    for (const auto* caster : casters)
        positions.push_back({ caster, caster->getPosition(observer.getTime()) });
    eclipseParametersForLight(observer, receiver, position, positions,
                               light, star->getRadius() / light.norm(), result);
}

BodyLighting
bodyLighting(const Observer& observer, const Body& body, std::span<const Star* const> stars,
              std::span<const BodyPosition> bodies, const ColorTemperatureTable& colors,
              float saturation, bool planetshine, bool eclipses, bool linearRendering)
{
    auto origin = body.getPosition(observer.getTime());
    std::vector<LightSource> sources;
    engine::setupLightSources(stars, origin, observer.getTime(), sources, saturation, colors, linearRendering);
    std::vector<SecondaryIlluminator> secondary;
    if (planetshine)
    {
        for (const auto& state : bodies)
        {
            const auto* reflector = state.body;
            if (reflector == &body || !reflector->isSecondaryIlluminator() || !state.illuminatesView)
                continue;
            secondary.push_back({ reflector, state.position.offsetFromKm(origin),
                                  reflector->getRadius(), 0 });
        }
        engine::setupSecondaryLightSources(secondary, sources);
    }
    LightingState state;
    engine::setupObjectLighting(sources, secondary, Eigen::Quaternionf::Identity(), Eigen::Vector3f::Ones(),
                                 Eigen::Vector3f::Zero(), true, state, linearRendering);
    BodyLighting result;
    result.count = state.nLights;
    for (unsigned int i = 0; i < state.nLights; ++i)
    {
        const auto& source = state.lights[i];
        auto& destination = result.lights[i];
        Eigen::Vector3f direction = observer.getOrientationf() * source.direction_eye;
        destination.direction = { direction.x(), direction.y(), direction.z(), source.apparentSize };
        Eigen::Vector3f color = source.color.toVector3() * source.irradiance;
        destination.color = { color.x(), color.y(), color.z(), 0 };
        if (eclipses && source.castsShadows)
            eclipseParametersForLight(observer, body, origin, bodies, source.position,
                                       source.apparentSize, destination.eclipses);
    }
    return result;
}

float
atmosphereShellHeight(const Body& body, const ScatteringSettings& settings)
{
    const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
    if (atmosphere == nullptr)
        return 0;
    return atmosphere->getLegacyScaleHeight() * -std::log(settings.extinctionThreshold);
}

bool
atmosphereParameters(const Body& body, const LitMeshPipeline::Parameters& base,
                       const ScatteringSettings& settings, ScatteringParameters& result, std::string& error)
{
    error.clear();
    result = {};
    const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
    if (atmosphere == nullptr || atmosphere->mieScaleHeight <= 0)
        return true;
    if (!std::isfinite(settings.extinctionThreshold) || settings.extinctionThreshold <= 0 ||
        settings.extinctionThreshold >= 1 || settings.segments < 1 || settings.segments > 16)
    {
        error = "Invalid WebGPU atmospheric extinction threshold or integration segment count.";
        return false;
    }
    float radius = body.getRadius();
    bool separate = settings.separateScaleHeights && atmosphere->hasValidScaleHeights();
    float mieHeight = separate ? atmosphere->mieScaleHeight : atmosphere->getLegacyScaleHeight();
    float rayleighHeight = separate ? atmosphere->rayleighScaleHeight : mieHeight;
    float mie = separate ? atmosphere->mieCoeff : atmosphere->getLegacyMieCoeff();
    Eigen::Map<const Eigen::Matrix4f> view(base.viewFromModel.data());
    Eigen::Matrix4f inverse = view.inverse();
    std::copy_n(inverse.data(), 16, result.atmosphereFromView.begin());
    Eigen::Vector3f light = (inverse.topLeftCorner<3, 3>() *
        Eigen::Vector3f(base.lightDirection.data())).normalized();
    float g = atmosphere->miePhaseAsymmetry;
    result.radiusScaleHeights = { 1.0f + atmosphereShellHeight(body, settings) / radius, 1,
                                   radius / mieHeight, radius / rayleighHeight };
    result.mieRayleigh = { mie * radius, atmosphere->rayleighCoeff.x() * radius,
                           atmosphere->rayleighCoeff.y() * radius, atmosphere->rayleighCoeff.z() * radius };
    result.absorptionPhase = { atmosphere->absorptionCoeff.x() * radius,
                               atmosphere->absorptionCoeff.y() * radius,
                               atmosphere->absorptionCoeff.z() * radius, 1.55f * g - 0.55f * g * g * g };
    result.lightDirection = { light.x(), light.y(), light.z(), 0 };
    result.lightColor = { base.lightColor[0], base.lightColor[1], base.lightColor[2], 0 };
    result.integration[0] = static_cast<float>(settings.segments);
    result.integration[1] = static_cast<float>(base.additionalLightCount);
    result.additionalLights = base.additionalLights;
    result.eclipses = base.eclipses;
    result.rings = base.ringShadow;
    Eigen::Map<const Eigen::Matrix4f> ringFromView(base.ringShadow.ringFromSpace.data());
    Eigen::Matrix4f ringFromAtmosphere = ringFromView * view;
    std::copy_n(ringFromAtmosphere.data(), 16, result.rings.ringFromSpace.begin());
    for (auto& shadow : result.eclipses.shadows)
    {
        Eigen::Map<Eigen::Vector4f> s(shadow.texGenS.data());
        Eigen::Map<Eigen::Vector4f> t(shadow.texGenT.data());
        s = (view.transpose() * s).eval();
        t = (view.transpose() * t).eval();
    }
    for (unsigned int i = 0; i < base.additionalLightCount; ++i)
    {
        auto& source = result.additionalLights[i];
        light = (inverse.topLeftCorner<3, 3>() * Eigen::Vector3f(source.direction.data())).normalized();
        source.direction = { light.x(), light.y(), light.z(), 0 };
        Eigen::Map<const Eigen::Matrix4f> ring(source.rings.ringFromSpace.data());
        ringFromAtmosphere = ring * view;
        std::copy_n(ringFromAtmosphere.data(), 16, source.rings.ringFromSpace.begin());
        for (auto& shadow : source.eclipses.shadows)
        {
            Eigen::Map<Eigen::Vector4f> s(shadow.texGenS.data());
            Eigen::Map<Eigen::Vector4f> t(shadow.texGenT.data());
            s = (view.transpose() * s).eval();
            t = (view.transpose() * t).eval();
        }
    }
    if (!result.valid())
    {
        error = "Invalid WebGPU atmospheric coefficients, scale heights, or body transform.";
        return false;
    }
    return true;
}

bool
bodyParameters(const Observer& observer, const Body& body, bool normalizedGeometry,
                 const EllipsoidRenderer::DepthInterval& interval, float aspect,
                 LitMeshPipeline::Parameters& parameters, std::string& error, const BodyLighting* lighting)
{
    error.clear();
    const auto* system = body.getSystem();
    const auto* star = system == nullptr ? nullptr : system->getStar();
    double radius = body.getRadius();
    float fov = observer.getFOV();
    if (star == nullptr || !std::isfinite(radius) || radius <= 0 ||
        !std::isfinite(aspect) || aspect <= 0 || !std::isfinite(fov) ||
        fov <= 0 || fov >= std::numbers::pi_v<float> ||
        !std::isfinite(interval.nearPlaneKm) || !std::isfinite(interval.farPlaneKm) ||
        interval.nearPlaneKm <= 0 || interval.farPlaneKm <= interval.nearPlaneKm)
    {
        error = "Invalid WebGPU body, lighting star, camera, or depth interval.";
        return false;
    }
    Eigen::Vector3f scale = normalizedGeometry ? Eigen::Vector3f(body.getSemiAxes() / radius)
        : Eigen::Vector3f::Constant(static_cast<float>(body.getGeometryScale() / radius));
    if (!scale.allFinite() || scale.minCoeff() <= 0)
    {
        error = "Invalid WebGPU body scale.";
        return false;
    }
    auto position = body.getPosition(observer.getTime());
    Eigen::Vector3d relative = position.offsetFromKm(observer.getPosition());
    Eigen::Vector3d lightOffset = star->getPosition(observer.getTime()).offsetFromKm(position);
    Eigen::Vector3f light = lightOffset.normalized().cast<float>();
    Eigen::Matrix3f rotation = (body.getGeometryOrientation() * body.getOrientation(observer.getTime()).cast<float>())
        .conjugate().toRotationMatrix();
    if (!objectParameters(observer, relative, radius, rotation, scale, interval, aspect, parameters, error))
        return false;
    light = observer.getOrientationf().toRotationMatrix() * light;
    parameters.lightDirection = { light.x(), light.y(), light.z() };
    parameters.lightApparentSize = star->getRadius() / lightOffset.norm();
    if (lighting != nullptr)
    {
        parameters.ambientLight = lighting->ambientLight;
        parameters.additionalLightCount = lighting->count > 0 ? lighting->count - 1 : 0;
        parameters.lightColor = { 0, 0, 0 };
        parameters.eclipses = {};
        if (lighting->count > 0)
        {
            const auto& primary = lighting->lights[0];
            std::copy_n(primary.direction.begin(), 3, parameters.lightDirection.begin());
            parameters.lightApparentSize = primary.direction[3];
            std::copy_n(primary.color.begin(), 3, parameters.lightColor.begin());
            parameters.eclipses = primary.eclipses;
            std::copy_n(lighting->lights.begin() + 1, parameters.additionalLightCount,
                        parameters.additionalLights.begin());
        }
    }
    return true;
}

bool
objectParameters(const Observer& observer, const Eigen::Vector3d& relativeKm, double radius,
                   const Eigen::Matrix3f& rotation, const Eigen::Vector3f& scale,
                   const EllipsoidRenderer::DepthInterval& interval, float aspect,
                   LitMeshPipeline::Parameters& parameters, std::string& error)
{
    error.clear();
    float fov = observer.getFOV();
    if (!relativeKm.allFinite() || !std::isfinite(radius) || radius <= 0 ||
        !rotation.allFinite() || !scale.allFinite() || scale.minCoeff() <= 0 ||
        !std::isfinite(aspect) || aspect <= 0 || !std::isfinite(fov) ||
        fov <= 0 || fov >= std::numbers::pi_v<float> ||
        !std::isfinite(interval.nearPlaneKm) || !std::isfinite(interval.farPlaneKm) ||
        interval.nearPlaneKm <= 0 || interval.farPlaneKm <= interval.nearPlaneKm)
    {
        error = "Invalid WebGPU object transform, camera, or depth interval.";
        return false;
    }
    Eigen::Matrix4f model = Eigen::Matrix4f::Identity();
    model.topLeftCorner<3, 3>() = rotation * scale.asDiagonal();
    model.topRightCorner<3, 1>() = (relativeKm / radius).cast<float>();
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = observer.getOrientationf().toRotationMatrix();
    Eigen::Matrix4f clip = math::Perspective(math::radToDeg(fov), aspect,
        static_cast<float>(interval.nearPlaneKm / radius),
        static_cast<float>(interval.farPlaneKm / radius)) * view * model;
    Eigen::Matrix4f normal = Eigen::Matrix4f::Identity();
    normal.topLeftCorner<3, 3>() = view.topLeftCorner<3, 3>() * rotation * scale.cwiseInverse().asDiagonal();
    Eigen::Matrix4f viewModel = view * model;
    std::copy_n(clip.data(), 16, parameters.clipFromModel.begin());
    std::copy_n(normal.data(), 16, parameters.normalFromModel.begin());
    std::copy_n(viewModel.data(), 16, parameters.viewFromModel.begin());
    return true;
}

} // namespace celestia::render::webgpu
