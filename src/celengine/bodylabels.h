// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <span>
#include <optional>
#include <string>
#include <vector>

#include <Eigen/Core>

#include <celmath/frustum.h>
#include "body.h"
#include "rendercolors.h"
#include "renderflags.h"
#include "marker.h"

struct RenderListEntry;

namespace celestia::engine
{

struct BodyLabel
{
    Eigen::Vector3f position;
    std::string text;
    Color color;
};

struct LocationLabel
{
    BodyLabel label;
    std::optional<MarkerSymbol> marker;
    float markerSize{ 8 };
};

struct LocationLabelOptions
{
    Eigen::Quaternionf cameraOrientation;
    float pixelSize;
    float minimumFeatureSize;
    float nearDistance;
    std::uint64_t filter;
    int screenDpi;
    Color color;
};

std::vector<LocationLabel> buildLocationLabels(const Body&, const Eigen::Vector3d& position,
    const Eigen::Quaterniond& bodyOrientation, const LocationLabelOptions&);

BodyClassification translateLabelModeToClassMask(RenderLabels);
std::vector<BodyLabel> buildBodyLabels(std::span<const RenderListEntry>, const math::InfiniteFrustum&,
                                       double time, float pixelSize, float minimumOrbitSize,
                                       RenderLabels, const RendererColors&);

} // namespace celestia::engine
