// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <optional>
#include <span>
#include <vector>
#include <celmath/frustum.h>

#include "marker.h"

namespace celestia::engine
{

struct MarkerGeometry
{
    enum class Primitive { Lines, Triangles, TriangleFan };
    std::span<const float> coordinates;
    Primitive primitive;
};

std::optional<MarkerGeometry> markerGeometry(MarkerSymbol, float size);
MarkerGeometry selectionPointerGeometry();

struct MarkerAnnotation
{
    enum class Layer { Background, Sorted, Foreground };
    MarkerRepresentation representation;
    Eigen::Vector3d position;
    float size;
    Layer layer;
    // Deferred consumers must retain the original representation, not this batch's copy.
    const MarkerRepresentation* source{ nullptr };
};

std::vector<MarkerAnnotation> buildMarkerAnnotations(std::span<const Marker>,
    const UniversalCoord& position, const Eigen::Quaterniond& orientation,
    double time, float pixelSize, double cosineViewCone);

std::vector<MarkerAnnotation> buildSelectionAnnotations(const Selection&, const UniversalCoord&,
    const math::InfiniteFrustum&, double time, float pixelSize, Color);

struct SelectionPointer
{
    Eigen::Vector2f center;
    float angle;
};

SelectionPointer selectionPointer(const Eigen::Vector3f& cameraDirection, float aspect);

} // namespace celestia::engine
