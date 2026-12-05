// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "scattering.h"

#include <algorithm>
#include <cmath>

namespace celestia::render::webgpu
{

bool
ScatteringParameters::valid() const
{
    auto finite = [](const auto& values)
    {
        return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
    };
    return eclipses.valid() && rings.valid() &&
        std::ranges::all_of(additionalLights, [](const auto& light) { return light.valid(); }) &&
        finite(atmosphereFromView) && finite(radiusScaleHeights) && finite(mieRayleigh) &&
        finite(absorptionPhase) && finite(lightDirection) && finite(lightColor) && finite(integration) &&
        integration[1] >= 0 && integration[1] <= additionalLights.size() &&
        integration[1] == std::floor(integration[1]) &&
        (radiusScaleHeights[0] == 0 ||
         (radiusScaleHeights[0] > radiusScaleHeights[1] && radiusScaleHeights[1] > 0 &&
          radiusScaleHeights[2] > 0 && radiusScaleHeights[3] > 0 &&
          std::ranges::all_of(mieRayleigh, [](float v) { return v >= 0; }) &&
          absorptionPhase[0] >= 0 && absorptionPhase[1] >= 0 && absorptionPhase[2] >= 0 &&
          std::abs(absorptionPhase[3]) < 1 &&
          lightDirection[0] * lightDirection[0] + lightDirection[1] * lightDirection[1] +
              lightDirection[2] * lightDirection[2] > 0 &&
          integration[0] >= 1 && integration[0] <= 16));
}

} // namespace celestia::render::webgpu
