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

ScatteringSpecialization::ScatteringSpecialization(const ScatteringParameters& parameters)
{
    bool enabled = parameters.radiusScaleHeights[0] != 0;
    auto primaryEclipses = enabled ? parameters.eclipses.activeSpan() : 0u;
    std::uint32_t otherEclipses = 0;
    bool rings = enabled && parameters.rings.geometry[2] != 0;
    auto lightCount = enabled ? static_cast<std::uint32_t>(parameters.integration[1]) : 0u;
    for (std::uint32_t i = 0; i < lightCount; ++i)
    {
        otherEclipses = std::max(otherEclipses, parameters.additionalLights[i].eclipses.activeSpan());
        rings |= parameters.additionalLights[i].rings.geometry[2] != 0;
    }
    bool separate = enabled && parameters.radiusScaleHeights[2] != parameters.radiusScaleHeights[3];
    auto segments = enabled ? static_cast<std::uint32_t>(parameters.integration[0]) : 1u;
    bool eclipses = primaryEclipses != 0 || otherEclipses != 0;
    key = static_cast<std::uint32_t>(enabled) |
        (static_cast<std::uint32_t>(eclipses) << 1) |
        (static_cast<std::uint32_t>(rings) << 2) |
        (static_cast<std::uint32_t>(separate) << 3) | (segments << 4) | (lightCount << 9) |
        (primaryEclipses << 12) | (otherEclipses << 15);
    constants = {
        wgpu::ConstantEntry{ .key = "specializeAtmosphere", .value = 1 },
        wgpu::ConstantEntry{ .key = "enableAtmosphere", .value = enabled ? 1.0 : 0.0 },
        wgpu::ConstantEntry{ .key = "atmosphereEclipses", .value = eclipses ? 1.0 : 0.0 },
        wgpu::ConstantEntry{ .key = "atmosphereRings", .value = rings ? 1.0 : 0.0 },
        wgpu::ConstantEntry{ .key = "atmosphereSegments", .value = static_cast<double>(segments) },
        wgpu::ConstantEntry{ .key = "atmosphereLightCount", .value = static_cast<double>(lightCount) },
        wgpu::ConstantEntry{ .key = "separateAtmosphereHeights", .value = separate ? 1.0 : 0.0 },
        wgpu::ConstantEntry{ .key = "atmospherePrimaryEclipses", .value = static_cast<double>(primaryEclipses) },
        wgpu::ConstantEntry{ .key = "atmosphereOtherEclipses", .value = static_cast<double>(otherEclipses) },
    };
}

} // namespace celestia::render::webgpu
