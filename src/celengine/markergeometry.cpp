// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "markergeometry.h"

#include <array>
#include <cstddef>
#include <algorithm>
#include <cmath>
#include <celastro/astro.h>
#include "body.h"

namespace celestia::engine
{
namespace
{
#include "markers.inc"
}

std::optional<MarkerGeometry>
markerGeometry(MarkerSymbol symbol, float size)
{
    using Primitive = MarkerGeometry::Primitive;
    auto hollow = [](std::size_t index) -> MarkerGeometry
    {
        const auto& range = HollowMarkerRanges[index];
        return { std::span(HollowMarkersData).subspan(range[0] * 2, range[1] * 2), Primitive::Lines };
    };
    auto filled = [](std::size_t index, Primitive primitive = Primitive::Triangles) -> MarkerGeometry
    {
        const auto& range = FilledMarkerRanges[index];
        return { std::span(FilledMarkersData).subspan(range[0] * 2, range[1] * 2), primitive };
    };
    switch (symbol)
    {
    case MarkerSymbol::Square: return hollow(0);
    case MarkerSymbol::Triangle: return hollow(1);
    case MarkerSymbol::Diamond: return hollow(2);
    case MarkerSymbol::Plus: return hollow(3);
    case MarkerSymbol::X: return hollow(4);
    case MarkerSymbol::Circle: return hollow(size <= 40 ? 5 : 6);
    case MarkerSymbol::FilledSquare: return filled(0, Primitive::TriangleFan);
    case MarkerSymbol::RightArrow: return filled(1);
    case MarkerSymbol::LeftArrow: return filled(2);
    case MarkerSymbol::UpArrow: return filled(3);
    case MarkerSymbol::DownArrow: return filled(4);
    case MarkerSymbol::Disk: return filled(size <= 40 ? 7 : 8, Primitive::TriangleFan);
    case MarkerSymbol::Crosshair: return filled(6);
    default: return std::nullopt;
    }
}

MarkerGeometry selectionPointerGeometry()
{
    const auto& range = FilledMarkerRanges[5];
    return { std::span(FilledMarkersData).subspan(range[0] * 2, range[1] * 2),
             MarkerGeometry::Primitive::Triangles };
}

SelectionPointer selectionPointer(const Eigen::Vector3f& direction, float aspect)
{
    float angle = std::atan2(direction.y(), direction.x());
    float x = std::cos(angle), y = std::sin(angle);
    float extent = std::min(aspect / std::abs(x), 1 / std::abs(y));
    return { { x * extent / aspect, y * extent }, angle };
}

std::vector<MarkerAnnotation>
buildSelectionAnnotations(const Selection& selection, const UniversalCoord& position,
                           const math::InfiniteFrustum& frustum, double time, float pixelSize, Color color)
{
    if (selection.empty())
        return {};
    Eigen::Vector3d offset = selection.getPosition(time).offsetFromKm(position);
    double distance = offset.norm();
    if (distance <= 0 || !offset.allFinite() ||
        frustum.testSphere(offset, selection.radius()) == math::FrustumAspect::Outside)
        return {};
    float size = static_cast<float>(selection.radius() / distance) / pixelSize;
    double radius = selection.body() != nullptr ? selection.body()->getBoundingRadius() : selection.radius();
    offset *= 1 - radius * 1.01 / distance;
    auto layer = distance < astro::lightYearsToKilometers(1.0)
        ? MarkerAnnotation::Layer::Sorted : MarkerAnnotation::Layer::Background;
    return {
        { MarkerRepresentation(MarkerSymbol::Crosshair, 10, color), offset, size, layer },
        { MarkerRepresentation(MarkerSymbol::Crosshair, 10,
            Color(color.red(), color.green() + 0.3f, color.blue(), 0.4f)),
            offset, size, MarkerAnnotation::Layer::Foreground },
    };
}

std::vector<MarkerAnnotation>
buildMarkerAnnotations(std::span<const Marker> markers, const UniversalCoord& position,
                        const Eigen::Quaterniond& orientation, double time, float pixelSize,
                        double cosineViewCone)
{
    std::vector<MarkerAnnotation> annotations;
    Eigen::Vector3d view = orientation.conjugate() * -Eigen::Vector3d::UnitZ();
    for (const auto& marker : markers)
    {
        Eigen::Vector3d offset = marker.position(time).offsetFromKm(position);
        double distance = offset.norm();
        if (!(offset.dot(view) > cosineViewCone * distance))
            continue;
        float size = marker.sizing() == MarkerSizing::DistanceBasedSize
            ? static_cast<float>(marker.representation().size() / distance) / pixelSize : 0;
        auto layer = MarkerAnnotation::Layer::Foreground;
        if (marker.occludable())
        {
            if (distance < astro::lightYearsToKilometers(1.0))
            {
                double radius = marker.object().body() != nullptr
                    ? marker.object().body()->getBoundingRadius() : marker.object().radius();
                offset *= 1.0 - radius * 1.01 / distance;
                layer = MarkerAnnotation::Layer::Sorted;
            }
            else
                layer = MarkerAnnotation::Layer::Background;
        }
        annotations.push_back({ marker.representation(), offset, size, layer, &marker.representation() });
    }
    return annotations;
}

} // namespace celestia::engine
