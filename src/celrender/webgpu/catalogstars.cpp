// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "catalogstars.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/observer.h>
#include <celengine/pointstarrenderer.h>
#include <celengine/psfstarvertexbuffer.h>
#include <celengine/projectionmode.h>
#include <celengine/star.h>
#include <celengine/starcolors.h>
#include <celengine/stardb.h>
#include <celmath/geomutil.h>

#include "context.h"
#include "rendertarget.h"
#include "starfield.h"
#include "legacystars.h"

namespace celestia::render::webgpu
{

namespace astro = celestia::astro;
namespace detail = celestia::engine::detail;

struct CatalogStars::Impl : celestia::engine::StarHandler
{
    struct PsfColor
    {
        Color source;
        Color normalized;
        float greenScale{ 1 };
    };

    explicit Impl(Context& value) : context(value), field(value), legacy(value) {}

    void process(const Star& star, float distance, float irradiance) override
    {
        if (distance > options->distanceLimit ||
            std::binary_search(excluded.begin(), excluded.end(), &star, std::less<const Star*>{}))
            return;
        Eigen::Vector3f relative = (star.getPosition().cast<double>() - observerPosition).cast<float>();
        if (relative.dot(viewNormal) <= 0.0f && relative.x() * relative.x() >= 0.1f &&
            star.getOrbitalRadius() <= 0.0f)
            return;
        if (distance < 1.0f || star.getOrbitalRadius() > distance * pixelSize)
        {
            relative = (-observer->getPosition().offsetFromKm(star.getPosition(observer->getTime())) *
                        astro::kilometersToLightYears(1.0)).cast<float>();
            distance = relative.norm();
            if (distance <= 0.0f)
                return;
            irradiance = star.getApparentIrradiance(distance);
        }
        if (options->style != StarStyle::PointSpreadFunction)
        {
            if (irradiance <= 0 || distance <= 0)
                return;
            auto color = colors.lookupColor(star.getTemperature());
            auto appearance = detail::legacyPointAppearance(irradiance, BaseStarDiscSize * options->pointScale,
                options->style == StarStyle::ScaledDiscStars, response.logExposure, response.scale, 0);
            if (collectLabels)
                labels.push_back({ &star, relative, irradiance });
            relative = relative.normalized() * 100.0f;
            if (appearance.alpha > 0)
            {
                auto rgba = Color(color, appearance.alpha).toVector4();
                float diameter = options->style == StarStyle::PointStars ? options->pointScale : appearance.discSize;
                legacyPoints.push_back({ { relative.x(), relative.y(), relative.z() }, diameter * 0.5f,
                    { rgba.x(), rgba.y(), rgba.z(), rgba.w() } });
            }
            if (appearance.glareSize > 0 && appearance.glareAlpha > 0)
            {
                auto rgba = Color(color, appearance.glareAlpha).toVector4();
                legacyGlows.push_back({ { relative.x(), relative.y(), relative.z() }, appearance.glareSize * 0.5f,
                    { rgba.x(), rgba.y(), rgba.z(), rgba.w() } });
            }
            return;
        }
        float dimmed = detail::psfSoftClip(irradiance, minimumIrradiance);
        if (dimmed <= 0.0f || distance <= 0.0f)
            return;
        if (collectLabels)
            labels.push_back({ &star, relative, irradiance });
        Color sourceColor = colors.lookupColor(star.getTemperature());
        auto key = std::bit_cast<std::uint32_t>(sourceColor);
        auto& cached = psfColors[(key * 2654435761u) >> 22];
        if (cached.source != sourceColor)
        {
            cached.source = sourceColor;
            cached.normalized = psfGreenNormalization(sourceColor, 0.1f, cached.greenScale);
        }
        Color color = cached.normalized;
        float peak = peakScale * dimmed * cached.greenScale;
        StarInstance instance{
            { relative.x(), relative.y(), relative.z() },
            peak, { color.red(), color.green(), color.blue() },
        };
        points.push_back(instance);
        if (peak > 1.0f && options->optimization > 0.0f)
        {
            instance.alpha = detail::psfGlowOnset(peak);
            if (options->maxIrradiance > 0.0f)
                instance.peakRadiance = peak / (peak / options->maxIrradiance + 1.0f);
            glows.push_back(instance);
        }
    }

    Context& context;
    StarField field;
    LegacyStars legacy;
    ColorTemperatureTable colors{ ColorTableType::SunWhite };
    std::array<PsfColor, 1024> psfColors;
    const Observer* observer{ nullptr };
    const Options* options{ nullptr };
    Eigen::Vector3d observerPosition;
    Eigen::Vector3f viewNormal;
    std::vector<StarInstance> points;
    std::vector<StarInstance> glows;
    std::vector<SpriteInstance> legacyPoints, legacyGlows;
    detail::LegacyStarResponse response;
    std::vector<engine::StarLabelCandidate> labels;
    bool collectLabels{ false };
    std::vector<const Star*> excluded;
    float peakScale{ 0.0f };
    float minimumIrradiance{ 0.0f };
    float pixelSize{ 0.0f };
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

CatalogStars::CatalogStars(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
CatalogStars::~CatalogStars() = default;

bool CatalogStars::Options::valid() const
{
    return std::isfinite(exposure) && exposure > 0 &&
        std::isfinite(atmosphereBrightness) && atmosphereBrightness >= 0 && atmosphereBrightness <= 1 &&
        std::isfinite(pointRadius) && pointRadius > 0 &&
        std::isfinite(pointScale) && pointScale > 0 &&
        std::isfinite(optimization) && optimization >= 0 && optimization < std::numbers::pi_v<float> &&
        std::isfinite(dimClipFactor) && dimClipFactor > 0 &&
        std::isfinite(maxIrradiance) && maxIrradiance >= 0 &&
        std::isfinite(faintestMagnitude) && std::isfinite(saturationMagnitude) &&
        std::isfinite(distanceLimit) && distanceLimit >= 0 &&
        style >= StarStyle::FuzzyPointStars && style < StarStyle::StarStyleCount &&
        colors >= ColorTableType::Enhanced && colors <= ColorTableType::VegaWhite;
}

detail::LegacyStarResponse CatalogStars::Options::legacyResponse(float fovRadians) const
{
    float field = math::radToDeg(fovRadians) / engine::standardFOV;
    return detail::legacyStarResponse(faintestMagnitude, saturationMagnitude, 0.12f * field * field + 1.0f,
                                      style == StarStyle::ScaledDiscStars);
}

float CatalogStars::Options::minimumIrradiance(bool linearRendering) const
{
    if (style != StarStyle::PointSpreadFunction)
        return astro::magToIrradiance(faintestMagnitude);
    auto scale = detail::psfPeakRadianceScale(pointRadius, exposure, atmosphereBrightness);
    return detail::psfMinimumIrradiance(scale,
        (linearRendering ? astro::LOWEST_IRRADIATION_SRGB : astro::LOWEST_IRRADIATION) * dimClipFactor);
}

bool
CatalogStars::render(const Observer& observer, const StarDatabase& catalog, const Options& options,
                      RenderTarget& target, std::string& error, std::span<const Star* const> excluded,
                      bool clear, bool collectLabels, const wgpu::RenderPassEncoder& passOverride)
{
    error.clear();
    float fov = observer.getFOV();
    if (target.width() == 0 || target.height() == 0 ||
        !std::isfinite(fov) || fov <= 0.0f || fov >= std::numbers::pi_v<float> ||
        !options.valid())
    {
        error = "Invalid WebGPU catalog rendering parameters.";
        return false;
    }
    auto& impl = *m_impl;
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        if (!impl.field.initialize(target.format(), target.samples(), error))
            return false;
        impl.samples = target.samples();
        impl.format = target.format();
    }
    impl.observer = &observer;
    impl.options = &options;
    impl.observerPosition = observer.getPosition().toLy();
    impl.viewNormal = observer.getOrientationf().conjugate() * -Eigen::Vector3f::UnitZ();
    impl.pixelSize = 2.0f * std::tan(fov * 0.5f) / static_cast<float>(target.height());
    impl.points.clear();
    impl.glows.clear();
    impl.legacyPoints.clear();
    impl.legacyGlows.clear();
    impl.response = options.legacyResponse(fov);
    if (impl.colors.type() != options.colors)
        impl.colors.setType(options.colors);
    impl.labels.clear();
    impl.collectLabels = collectLabels;
    impl.excluded.assign(excluded.begin(), excluded.end());
    std::ranges::sort(impl.excluded, std::less<const Star*>{});
    impl.peakScale = detail::psfPeakRadianceScale(options.pointRadius, options.exposure, options.atmosphereBrightness);
    impl.minimumIrradiance = detail::psfMinimumIrradiance(
        impl.peakScale, (impl.context.linearRendering() ? astro::LOWEST_IRRADIATION_SRGB :
                                                        astro::LOWEST_IRRADIATION) * options.dimClipFactor);
    float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
    catalog.findVisibleStars(impl, impl.observerPosition.cast<float>(), observer.getOrientationf(),
                             fov, aspect,
                             options.style == StarStyle::PointSpreadFunction
                                ? std::min(astro::magToIrradiance(options.faintestMagnitude), impl.minimumIrradiance)
                                : options.minimumIrradiance(impl.context.linearRendering()));
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = observer.getOrientationf().toRotationMatrix();
    Eigen::Matrix4f matrix = math::Perspective(math::radToDeg(fov), aspect, 0.1f, 1000.0f) * view;
    StarField::Parameters parameters;
    std::copy_n(matrix.data(), parameters.clipFromWorld.size(), parameters.clipFromWorld.begin());
    parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
    parameters.pointRadius = options.pointRadius;
    parameters.pointScale = options.pointScale;
    parameters.optimization = options.optimization;
    parameters.minimumRadiance = impl.context.linearRendering() ? astro::LOWEST_IRRADIATION_SRGB :
                                                                 astro::LOWEST_IRRADIATION;
    // Resolved nearby objects use the depth-partitioned geometry pass.
    parameters.shellRadius = 100.0f;
    auto encoder = passOverride == nullptr ? impl.context.device().CreateCommandEncoder() : nullptr;
    auto pass = passOverride != nullptr ? passOverride : target.beginPass(encoder, { 0, 0, 0, 1 }, clear);
    pass.SetViewport(0, 0, static_cast<float>(target.width()), static_cast<float>(target.height()), 0, 1);
    bool success = options.style == StarStyle::PointSpreadFunction
        ? impl.field.draw(pass, impl.points, parameters, StarField::Mode::Point, error)
        : impl.legacy.draw(pass, impl.legacyPoints, impl.legacyGlows, parameters.clipFromWorld,
                           options.style == StarStyle::PointStars, target, error);
    if (success && options.style == StarStyle::PointSpreadFunction && !impl.glows.empty())
        success = impl.field.draw(pass, impl.glows, parameters, StarField::Mode::Glow, error);
    if (passOverride == nullptr)
        pass.End();
    if (!success)
        return false;
    if (passOverride == nullptr)
    {
        auto commands = encoder.Finish();
        impl.context.queue().Submit(1, &commands);
    }
    return true;
}

std::size_t
CatalogStars::visibleStarCount() const
{
    return m_impl->points.size() + m_impl->legacyPoints.size();
}

std::span<const engine::StarLabelCandidate> CatalogStars::labelCandidates() const { return m_impl->labels; }

} // namespace celestia::render::webgpu
