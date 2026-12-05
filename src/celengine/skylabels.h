// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <optional>
#include <Eigen/Core>

#include "marker.h"
#include "rendercolors.h"

class DeepSkyObject;
class Star;

namespace celestia::engine
{

struct LabelResponse
{
    float thresholdIrradiance;
    float responseScale;
};

struct StarLabelCandidate
{
    const Star* star;
    Eigen::Vector3f relativeLightYears;
    float irradiance;
};

struct DeepSkyLabelCandidate
{
    const DeepSkyObject* object;
    Eigen::Vector3f relativeLightYears;
    double distance;
    float irradiance;
};

struct DeepSkyLabelStyle
{
    Color color;
    std::optional<MarkerSymbol> marker;
    float symbolSize{ 0 };
    Color markerColor;
};

LabelResponse skyLabelResponse(float faintestMagnitude, float pixelSize, int screenDpi, bool stars);
float starLabelOpacity(float irradiance, LabelResponse);
std::optional<DeepSkyLabelStyle> deepSkyLabelStyle(const DeepSkyObject&, double distance, float irradiance,
                                                  float pixelSize, LabelResponse, const RendererColors&);

} // namespace celestia::engine
