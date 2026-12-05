// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "bodypoints.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/body.h>
#include <celengine/observer.h>
#include <celengine/pointstarrenderer.h>
#include <celengine/psfstarvertexbuffer.h>
#include <celengine/star.h>
#include <celengine/starcolors.h>
#include <celmath/geomutil.h>

#include "rendertarget.h"
#include "context.h"

namespace celestia::render::webgpu
{

namespace detail = celestia::engine::detail;

bool
BodyPoints::draw(const Observer& observer, const Body& body, float irradiance,
                   const CatalogStars::Options& options, float distanceToScreen,
                   const RenderTarget& target, const EllipsoidRenderer::DepthInterval& interval,
                   const wgpu::RenderPassEncoder& pass, std::string& error)
{
    error.clear();
    if (!options.valid() || !std::isfinite(distanceToScreen) || distanceToScreen <= 0)
    {
        error = "Invalid WebGPU planetary point settings.";
        return false;
    }
    if (!body.isVisibleAsPoint())
        return true;
    auto color = body.getSurface().color.linearize(m_context.linearRendering());
    float maxColor = color.toVector3().maxCoeff();
    if (maxColor <= 0)
        return true;
    Eigen::Vector3f position = body.getPosition(observer.getTime())
        .offsetFromKm(observer.getPosition()).cast<float>();
    return drawPoint(observer, position, body.getRadius(), color * (1.0f / maxColor), irradiance,
                      false, false, options, distanceToScreen, target, interval, pass, error);
}

bool
BodyPoints::drawStar(const Observer& observer, const Star& star, const CatalogStars::Options& options,
                      float distanceToScreen, const RenderTarget& target,
                      const EllipsoidRenderer::DepthInterval& interval,
                      const wgpu::RenderPassEncoder& pass, std::string& error)
{
    if (!options.valid())
    {
        error = "Invalid WebGPU stellar point settings.";
        return false;
    }
    Eigen::Vector3f position = star.getPosition(observer.getTime())
        .offsetFromKm(observer.getPosition()).cast<float>();
    if (m_colors.type() != options.colors)
        m_colors.setType(options.colors);
    float irradiance = star.getApparentIrradiance(astro::kilometersToLightYears(position.norm()));
    return drawPoint(observer, position, star.getRadius(), m_colors.lookupColor(star.getTemperature()),
                      irradiance, true, star.hasCorona(), options, distanceToScreen, target, interval, pass, error);
}

bool
BodyPoints::drawPoint(const Observer& observer, const Eigen::Vector3f& position, float radius,
                       const Color& sourceColor, float irradiance, bool emissive, bool useHalos,
                       const CatalogStars::Options& options, float distanceToScreen,
                       const RenderTarget& target, const EllipsoidRenderer::DepthInterval& interval,
                       const wgpu::RenderPassEncoder& pass, std::string& error)
{
    error.clear();
    if (!options.valid() || !std::isfinite(distanceToScreen) || distanceToScreen <= 0)
    {
        error = "Invalid WebGPU point-object settings.";
        return false;
    }
    Eigen::Matrix3f rotation = observer.getOrientationf().toRotationMatrix();
    float distance = position.norm();
    Eigen::Vector3f viewPosition = rotation * position;
    if (viewPosition.z() >= -radius || distance <= radius)
        return true;
    float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
    float discDistance = emissive ? distance : std::max(static_cast<float>(interval.nearPlaneKm), distance - radius);
    float discSize = radius / (discDistance * pixelSize);
    Eigen::Vector3f front = position + position * (radius / viewPosition.z());
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = rotation;
    Eigen::Matrix4f clip = math::Perspective(math::radToDeg(observer.getFOV()),
        static_cast<float>(target.width()) / target.height(),
        static_cast<float>(interval.nearPlaneKm), static_cast<float>(interval.farPlaneKm)) * view;
    if (options.style != StarStyle::PointSpreadFunction)
    {
        if (irradiance <= 0)
            return true;
        const bool scaled = options.style == StarStyle::ScaledDiscStars;
        float disc = discSize;
        float maximum = scaled ? MaxScaledDiscStarSize : 1.0f;
        if (!useHalos && disc >= maximum + 3.0f)
            return true;
        float fade = std::clamp((maximum + 3.0f - disc) / 3.0f, 0.0f, 1.0f);
        auto response = options.legacyResponse(observer.getFOV());
        auto appearance = detail::legacyPointAppearance(irradiance, BaseStarDiscSize * options.pointScale,
            scaled, response.logExposure, response.scale, 0);
        if (scaled && disc > MaxScaledDiscStarSize)
            appearance.glareAlpha = std::min(appearance.glareAlpha, 2.0f - disc / MaxScaledDiscStarSize);
        float pointDiameter = options.style == StarStyle::PointStars ? options.pointScale : appearance.discSize;
        std::vector<SpriteInstance> points, glows;
        auto rgba = Color(sourceColor, appearance.alpha * fade).toVector4();
        if (rgba.w() > 0)
            points.push_back({ { front.x(), front.y(), front.z() }, pointDiameter * 0.5f,
                               { rgba.x(), rgba.y(), rgba.z(), rgba.w() } });
        if (useHalos && appearance.glareAlpha > 0)
        {
            rgba = Color(sourceColor, appearance.glareAlpha * (emissive ? 1.0f : fade)).toVector4();
            float diameter = std::max(appearance.glareSize, appearance.discSize * disc / options.pointScale * 3.0f);
            glows.push_back({ { front.x(), front.y(), front.z() }, diameter * 0.5f,
                              { rgba.x(), rgba.y(), rgba.z(), rgba.w() } });
        }
        std::array<float, 16> projection;
        std::copy_n(clip.data(), 16, projection.begin());
        return m_legacy.draw(pass, points, glows, projection, options.style == StarStyle::PointStars, target, error);
    }
    float scale = detail::psfPeakRadianceScale(options.pointRadius, options.exposure, options.atmosphereBrightness);
    float minimum = detail::psfMinimumIrradiance(scale,
        (m_context.linearRendering() ? astro::LOWEST_IRRADIATION_SRGB : astro::LOWEST_IRRADIATION) * options.dimClipFactor);
    float dimmed = detail::psfSoftClip(irradiance, minimum);
    if (dimmed <= 0)
        return true;
    float greenScale = 1;
    auto color = psfGreenNormalization(sourceColor, 0.1f, greenScale);
    float peak = scale * dimmed * greenScale;
    StarInstance instance{
        { front.x(), front.y(), front.z() }, peak, { color.red(), color.green(), color.blue() },
    };
    if (m_samples != target.samples() || m_format != target.format())
    {
        if (!m_field.initialize(target.format(), target.samples(), error))
            return false;
        m_samples = target.samples();
        m_format = target.format();
    }
    StarField::Parameters parameters;
    std::copy_n(clip.data(), 16, parameters.clipFromWorld.begin());
    parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
    parameters.pointRadius = options.pointRadius;
    parameters.pointScale = options.pointScale;
    parameters.optimization = options.optimization;
    parameters.minimumRadiance = m_context.linearRendering() ? astro::LOWEST_IRRADIATION_SRGB :
                                                             astro::LOWEST_IRRADIATION;
    float fade = detail::psfPointFade(discSize, options.pointRadius, options.pointScale);
    instance.peakRadiance *= fade;
    if (fade > 0 && !m_field.draw(pass, std::span(&instance, 1), parameters, StarField::Mode::Point, error))
        return false;
    if (peak <= 1 || options.optimization <= 0)
        return true;
    // Physical display geometry, not camera zoom, sets the distance-derived glow fade.
    float unitPixelSize = 25.4f / (96.0f * options.pointScale * distanceToScreen);
    auto glow = detail::psfResolvedGlow(peak, distance, radius, discSize, pixelSize, unitPixelSize,
                                       options.pointRadius, options.pointScale, options.maxIrradiance, emissive);
    if (glow.alpha <= 0)
        return true;
    instance.peakRadiance = glow.peak;
    instance.alpha = glow.alpha;
    instance.limbRadius = glow.limbRadius;
    return m_field.draw(pass, std::span(&instance, 1), parameters, StarField::Mode::Glow, error);
}

} // namespace celestia::render::webgpu
