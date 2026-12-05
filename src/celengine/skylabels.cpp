// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "skylabels.h"

#include <algorithm>
#include <cmath>

#include <celastro/astro.h>
#include "deepskyobj.h"
#include "dsophotometry.h"

namespace celestia::engine
{

LabelResponse
skyLabelResponse(float faintestMagnitude, float pixelSize, int screenDpi, bool stars)
{
    float effectiveDistance = (400.0f / 25.4f) * pixelSize * screenDpi;
    float magnitude = (stars ? 1.2f : 2.0f) * std::max(1.0f,
        (faintestMagnitude - 4.0f) * (1.0f - 0.5f * std::log10(effectiveDistance)));
    return { astro::magToIrradiance(magnitude), (stars ? 3.5f : 1.0f) * astro::LN_MAG / magnitude };
}

float
starLabelOpacity(float irradiance, LabelResponse response)
{
    return irradiance > response.thresholdIrradiance
        ? std::min(1.0f, response.responseScale * std::log(irradiance / response.thresholdIrradiance)) : 0;
}

std::optional<DeepSkyLabelStyle>
deepSkyLabelStyle(const DeepSkyObject& object, double distance, float irradiance, float pixelSize,
                   LabelResponse response, const RendererColors& colors)
{
    double labelIrradiance = irradiance;
    if (distance < astro::LY_PER_10PARSEC)
        labelIrradiance *= detail::dsoIrradianceScale(distance);
    DeepSkyLabelStyle style{ Color::White, std::nullopt, 0, Color::White };
    float step = 6;
    switch (object.getLabelMask())
    {
    case RenderLabels::NebulaLabels:
    case RenderLabels::OpenClusterLabels:
    {
        if (distance < 0)
            return std::nullopt;
        bool nebula = object.getLabelMask() == RenderLabels::NebulaLabels;
        float reference = astro::magToIrradiance(nebula ? -7.5f : -6.0f);
        double ratio = astro::LY_PER_10PARSEC / distance;
        labelIrradiance = reference * ratio * ratio;
        style.marker = nebula ? MarkerSymbol::Square : MarkerSymbol::Circle;
        style.color = nebula ? colors.NebulaLabel : colors.OpenClusterLabel;
        style.symbolSize = static_cast<float>(object.getRadius() / distance) / pixelSize;
        step = nebula ? 6 : 4;
        break;
    }
    case RenderLabels::GalaxyLabels: style.color = colors.GalaxyLabel; break;
    case RenderLabels::GlobularLabels: style.color = colors.GlobularLabel; step = 3; break;
    default: break;
    }
    if (labelIrradiance <= response.thresholdIrradiance)
        return std::nullopt;
    style.markerColor = style.color;
    double opacity = step * response.responseScale * std::log(labelIrradiance / response.thresholdIrradiance);
    style.color.alpha(static_cast<float>(std::min(1.0, opacity)) * style.color.alpha());
    return style;
}

} // namespace celestia::engine
