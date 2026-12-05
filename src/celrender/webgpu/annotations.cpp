// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "annotations.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include <celengine/observer.h>
#include <celengine/markergeometry.h>
#include <celengine/universe.h>
#include <celengine/stardb.h>
#include <celengine/star.h>
#include <celengine/dsodb.h>
#include <celengine/deepskyobj.h>
#include <celephem/rotation.h>
#include <celmath/geomutil.h>

#include "context.h"
#include "rendertarget.h"
#include "text.h"
#include "markers.h"

namespace celestia::render::webgpu
{

struct Annotations::Impl
{
    using Layer = engine::MarkerAnnotation::Layer;
    enum class Kind { Body, Sky, Marker, Selection, Location, Reference };
    struct Item
    {
        engine::BodyLabel label;
        std::optional<engine::MarkerRepresentation> marker;
        float size{ 0 };
        Layer layer{ Layer::Sorted };
        Kind kind{ Kind::Body };
    };
    explicit Impl(Context& value) : context(value), markers(value) {}
    Context& context;
    std::unique_ptr<TextRenderer> text;
    std::vector<Item> labels;
    MarkerRenderer markers;
    std::size_t bodyCount{ 0 };
    std::size_t markersCount{ 0 };
    std::size_t skyCount{ 0 };
    std::size_t selectionCount{ 0 };
    std::size_t locationCount{ 0 };
    std::optional<engine::SelectionPointer> pointer;
    Options options;
    std::optional<float> nearest;
};

Annotations::Annotations(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
Annotations::~Annotations() = default;

bool
Annotations::prepare(const Observer& observer, const Universe& universe, std::span<const RenderListEntry> entries,
                     const Options& options,
                     const RenderTarget& target, std::string& error,
                     std::span<const engine::StarLabelCandidate> stars,
                     std::span<const engine::DeepSkyLabelCandidate> deepSky,
                     std::span<const engine::BodyLabel> referenceLabels)
{
    error.clear();
    auto& impl = *m_impl;
    impl.labels.clear();
    impl.nearest.reset();
    impl.pointer.reset();
    impl.selectionCount = 0;
    impl.locationCount = 0;
    impl.bodyCount = impl.markersCount = impl.skyCount = 0;
    if ((options.mode == RenderLabels::NoLabels || options.fonts.empty()) && !options.showMarkers &&
        !options.showSelection && referenceLabels.empty())
        return true;
    float fov = observer.getFOV();
    if (target.width() == 0 || target.height() == 0 || !std::isfinite(fov) ||
        fov <= 0 || fov >= std::numbers::pi_v<float> || options.screenDpi <= 0 ||
        !std::isfinite(options.textScale) || options.textScale <= 0 ||
        !std::isfinite(options.minimumOrbitSize) || options.minimumOrbitSize <= 0 || !std::isfinite(options.realTime) ||
        !std::isfinite(options.starFaintestMagnitude) || !std::isfinite(options.deepSkyFaintestMagnitude) ||
        !std::isfinite(options.minimumFeatureSize) || options.minimumFeatureSize < 0)
    {
        error = "Invalid WebGPU body label viewport, field of view, font scale, or size threshold.";
        return false;
    }
    if (!options.fonts.empty() && (impl.text == nullptr || impl.options.fonts != options.fonts ||
        impl.options.screenDpi != options.screenDpi || impl.options.textScale != options.textScale))
    {
        auto text = TextRenderer::create(impl.context, options.fonts, error, options.screenDpi, options.textScale);
        if (text == nullptr)
            return false;
        impl.text = std::move(text);
    }
    impl.options = options;
    if (!options.fonts.empty())
        for (const auto& label : referenceLabels)
            impl.labels.push_back({ label, std::nullopt, 0, Impl::Layer::Sorted, Impl::Kind::Reference });
    math::InfiniteFrustum frustum(fov, static_cast<float>(target.width()) / target.height(), 0.001f);
    frustum.transform(observer.getOrientationf().conjugate().toRotationMatrix());
    float pixelSize = 2 * std::tan(fov * 0.5f) / target.height();
    if (!options.fonts.empty())
        for (auto& label : engine::buildBodyLabels(entries, frustum, observer.getTime(), pixelSize,
                                                   options.minimumOrbitSize, options.mode, options.colors))
        {
            impl.labels.push_back({ std::move(label), std::nullopt, 0, Impl::Layer::Sorted });
            ++impl.bodyCount;
        }
    if (!options.fonts.empty() && util::is_set(options.mode, RenderLabels::LocationLabels))
    {
        engine::LocationLabelOptions locationOptions{ observer.getOrientationf(), pixelSize,
            options.minimumFeatureSize, 0.001f, observer.getLocationFilter(), options.screenDpi,
            options.colors.LocationLabel };
        for (const auto& entry : entries)
        {
            if (entry.renderableType != RenderListEntry::RenderableBody || entry.discSizeInPixels <= 1)
                continue;
            const auto& body = *entry.body;
            Eigen::Vector3d position = body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
            Eigen::Quaterniond orientation = body.getRotationModel(observer.getTime())->spin(observer.getTime()) *
                                             body.getEclipticToEquatorial(observer.getTime());
            for (auto& location : engine::buildLocationLabels(body, position, orientation, locationOptions))
            {
                std::optional<engine::MarkerRepresentation> marker;
                if (location.marker.has_value())
                    marker.emplace(*location.marker, location.markerSize, options.colors.LocationLabel);
                impl.labels.push_back({ std::move(location.label), std::move(marker), 0,
                                        Impl::Layer::Sorted, Impl::Kind::Location });
            }
        }
    }
    if (!options.fonts.empty() && util::is_set(options.mode, RenderLabels::StarLabels) &&
        universe.getStarCatalog() != nullptr)
    {
        const auto& catalog = *universe.getStarCatalog();
        auto response = engine::skyLabelResponse(options.starFaintestMagnitude, pixelSize, options.screenDpi, true);
        float aspect = static_cast<float>(target.width()) / target.height();
        float tangent = std::tan(fov * 0.5f);
        float cosine = 1 / std::sqrt(1 + tangent * tangent * (1 + aspect * aspect));
        Eigen::Vector3f normal = observer.getOrientationf().conjugate() * -Eigen::Vector3f::UnitZ();
        for (const auto& candidate : stars)
        {
            float opacity = engine::starLabelOpacity(candidate.irradiance, response);
            if (opacity <= 0 || candidate.relativeLightYears.normalized().dot(normal) <= cosine)
                continue;
            Color color = options.colors.StarLabel;
            color.alpha(color.alpha() * opacity);
            impl.labels.push_back({ { candidate.relativeLightYears,
                catalog.getStarName(*candidate.star, true), color }, std::nullopt, 0, Impl::Layer::Background, Impl::Kind::Sky });
        }
        for (const auto& entry : entries)
        {
            if (entry.renderableType != RenderListEntry::RenderableStar)
                continue;
            Eigen::Vector3f position = entry.position * (1 - 1.01f * entry.star->getRadius() / entry.distance);
            impl.labels.push_back({ { position, catalog.getStarName(*entry.star, true), options.colors.StarLabel },
                                    std::nullopt, 0, Impl::Layer::Sorted, Impl::Kind::Sky });
        }
    }
    if (!options.fonts.empty() && universe.getDSOCatalog() != nullptr)
    {
        auto response = engine::skyLabelResponse(options.deepSkyFaintestMagnitude, pixelSize, options.screenDpi, false);
        for (const auto& candidate : deepSky)
        {
            if (!util::is_set(options.mode, candidate.object->getLabelMask()))
                continue;
            auto style = engine::deepSkyLabelStyle(*candidate.object, candidate.distance, candidate.irradiance,
                                                   pixelSize, response, options.colors);
            if (!style.has_value())
                continue;
            std::optional<engine::MarkerRepresentation> marker;
            if (style->marker.has_value())
                marker.emplace(*style->marker, 8, style->markerColor);
            impl.labels.push_back({ { candidate.relativeLightYears,
                universe.getDSOCatalog()->getDSOName(candidate.object, true), style->color },
                std::move(marker), style->symbolSize, Impl::Layer::Background, Impl::Kind::Sky });
        }
    }
    if (options.showMarkers)
    {
        float aspect = static_cast<float>(target.width()) / target.height();
        double tangent = std::tan(fov * 0.5);
        double cosine = 1 / std::sqrt(1 + tangent * tangent * (1 + aspect * aspect));
        for (auto& marker : engine::buildMarkerAnnotations(universe.getMarkers(), observer.getPosition(),
                 observer.getOrientation(), observer.getTime(), pixelSize, cosine))
        {
            impl.labels.push_back({ { marker.position.cast<float>(), "", marker.representation.color() },
                                    std::move(marker.representation), marker.size, marker.layer, Impl::Kind::Marker });
            ++impl.markersCount;
        }
    }
    if (options.showSelection && !options.selection.empty())
    {
        auto selection = engine::buildSelectionAnnotations(options.selection, observer.getPosition(), frustum,
            observer.getTime(), pixelSize, options.colors.SelectionCursor);
        for (auto& marker : selection)
            impl.labels.push_back({ { marker.position.cast<float>(), "", marker.representation.color() },
                std::move(marker.representation), marker.size, marker.layer, Impl::Kind::Selection });
        if (selection.empty() && options.showSelectionPointer)
        {
            Eigen::Vector3d direction = options.selection.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
            if (direction.allFinite() && direction.squaredNorm() > 0)
                impl.pointer = engine::selectionPointer(observer.getOrientationf() * direction.normalized().cast<float>(),
                                                        static_cast<float>(target.width()) / target.height());
        }
    }
    for (auto& item : impl.labels)
        item.label.position = observer.getOrientationf() * item.label.position;
    std::erase_if(impl.labels, [](const auto& item)
    {
        return !item.label.position.allFinite() || item.label.position.z() >= 0;
    });
    impl.markersCount = std::ranges::count_if(impl.labels, [](const auto& item)
        { return item.kind == Impl::Kind::Marker; });
    impl.skyCount = std::ranges::count_if(impl.labels, [](const auto& item) { return item.kind == Impl::Kind::Sky; });
    impl.locationCount = std::ranges::count_if(impl.labels, [](const auto& item) { return item.kind == Impl::Kind::Location; });
    auto selectionItems = std::ranges::count_if(impl.labels, [](const auto& item) { return item.kind == Impl::Kind::Selection; });
    impl.selectionCount = selectionItems > 0 || impl.pointer.has_value() ? 1 : 0;
    impl.bodyCount = std::ranges::count_if(impl.labels, [](const auto& item) { return item.kind == Impl::Kind::Body; });
    for (const auto& item : impl.labels)
        if (item.layer == Impl::Layer::Sorted)
            impl.nearest = std::max(impl.nearest.value_or(item.label.position.z()), item.label.position.z());
    std::stable_sort(impl.labels.begin(), impl.labels.end(), [](const auto& a, const auto& b)
    {
        if (a.layer != b.layer)
            return a.layer < b.layer;
        return a.layer == Impl::Layer::Sorted && a.label.position.z() < b.label.position.z();
    });
    return true;
}

bool
Annotations::render(const Observer& observer, std::span<const engine::DepthBufferPartition> partitions,
                    const RenderTarget& depth, const RenderTarget& display, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    if (impl.labels.empty() && !impl.pointer.has_value())
        return true;
    if (partitions.empty() && impl.nearest.has_value())
    {
        error = "WebGPU body labels require prepared scene depth partitions.";
        return false;
    }
    float focal = display.height() / (2 * std::tan(observer.getFOV() * 0.5f));
    std::vector<TextRenderer::Run> runs;
    auto flushText = [&]()
    {
        if (runs.empty())
            return true;
        bool success = impl.text->render(runs, display, error, &depth);
        runs.clear();
        return success;
    };
    for (const auto& item : impl.labels)
    {
        const auto& label = item.label;
        float globalDepth = item.layer == Impl::Layer::Foreground ? 0 : 1;
        if (item.layer == Impl::Layer::Sorted)
        {
            auto partition = std::ranges::find_if(partitions, [&](const auto& interval)
            {
                return label.position.z() >= interval.farZ && label.position.z() <= interval.nearZ;
            });
            if (partition == partitions.end())
                continue;
            float near = -partition->nearZ, far = -partition->farZ;
            float distance = -label.position.z();
            if (near <= 0 || far <= near)
            {
                error = "Invalid WebGPU body label depth interval.";
                return false;
            }
            float z = far / (far - near) * (1 - near / distance);
            float count = static_cast<float>(partitions.size());
            float rangeStart = 1 - static_cast<float>(partition - partitions.begin() + 1) / count;
            globalDepth = rangeStart + std::clamp(z, 0.0f, 1.0f) / count;
        }
        Eigen::Matrix4f projection = math::Ortho2D(0.0f, static_cast<float>(display.width()),
                                                   0.0f, static_cast<float>(display.height()));
        projection(2, 3) = 2 * globalDepth - 1;
        float x = display.width() * 0.5f - focal * label.position.x() / label.position.z();
        float y = display.height() * 0.5f - focal * label.position.y() / label.position.z();
        if (std::abs(std::round(x) - x) < 0.001f)
            x = std::round(x);
        if (std::abs(std::round(y) - y) < 0.001f)
            y = std::round(y);
        auto rgba = label.color.linearize(impl.context.linearRendering()).toVector4();
        if (item.marker.has_value())
        {
            if (!flushText())
                return false;
            const auto& marker = *item.marker;
            float size = item.size > 0 ? item.size : marker.size();
            ScreenMarker screen{ marker.symbol(), { std::trunc(x), std::trunc(y) }, size, marker.color(),
                                 globalDepth, item.layer != Impl::Layer::Foreground };
            if (!impl.markers.render(std::span(&screen, 1), impl.options.screenDpi, impl.options.realTime,
                                     display, &depth, error))
                return false;
            if (item.kind == Impl::Kind::Sky || item.kind == Impl::Kind::Location)
            {
                float offset = 2 + std::trunc(marker.size() * 0.5f);
                runs.push_back({ label.text,
                    { std::trunc(x) + (impl.options.rightToLeft ? -offset : offset) + 0.125f,
                      std::trunc(y) - (item.kind == Impl::Kind::Location ? 0 : impl.text->height() * 0.5f) + 0.125f },
                    { rgba.x(), rgba.y(), rgba.z(), rgba.w() }, impl.options.rightToLeft ?
                        engine::LabelHorizontalAlignment::End : engine::LabelHorizontalAlignment::Start, projection });
                continue;
            }
            if (impl.text != nullptr && !impl.options.fonts.empty() && !marker.label().empty())
            {
                float offset = marker.size() * 0.5f + 0.125f;
                runs.push_back({ marker.label(),
                    { std::trunc(x) + (impl.options.rightToLeft ? -offset : offset),
                      std::trunc(y) - marker.size() * 0.5f - impl.text->height() + 0.125f },
                    { rgba.x(), rgba.y(), rgba.z(), rgba.w() },
                    impl.options.rightToLeft ? engine::LabelHorizontalAlignment::Start :
                                              engine::LabelHorizontalAlignment::End, projection });
                if (!flushText())
                    return false;
            }
            continue;
        }
        runs.push_back({ label.text, { x + (impl.options.rightToLeft ? -2.0f : 2.0f),
                            y - (item.kind == Impl::Kind::Location || item.kind == Impl::Kind::Reference ?
                                0 : impl.text->height() * 0.5f) },
                         { rgba.x(), rgba.y(), rgba.z(), rgba.w() },
                         impl.options.rightToLeft ? engine::LabelHorizontalAlignment::End :
                             engine::LabelHorizontalAlignment::Start, projection });
    }
    if (!flushText())
        return false;
    if (impl.pointer.has_value())
    {
        Color color = impl.options.colors.SelectionCursor;
        color.alpha(0.6f);
        ScreenMarker pointer{ engine::MarkerSymbol::RightArrow,
            { (impl.pointer->center.x() + 1) * display.width() * 0.5f,
              (impl.pointer->center.y() + 1) * display.height() * 0.5f },
            1, color, 0, false, impl.pointer->angle };
        return impl.markers.render(std::span(&pointer, 1), impl.options.screenDpi, impl.options.realTime,
                                    display, &depth, error);
    }
    return true;
}

std::optional<float> Annotations::nearestZ() const { return m_impl->nearest; }
std::size_t Annotations::count() const { return m_impl->bodyCount; }
bool Annotations::empty() const { return m_impl->labels.empty() && !m_impl->pointer.has_value(); }
std::size_t Annotations::markerCount() const { return m_impl->markersCount; }
std::size_t Annotations::skyLabelCount() const { return m_impl->skyCount; }
std::size_t Annotations::selectionCount() const { return m_impl->selectionCount; }
std::size_t Annotations::locationCount() const { return m_impl->locationCount; }

} // namespace celestia::render::webgpu
