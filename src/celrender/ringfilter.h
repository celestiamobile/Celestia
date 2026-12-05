// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <cmath>

namespace celestia::render
{

inline float ringShadowTextureFootprint(float projectedWidth, float projectedPixels,
                                       float ringDistance, float lightApparentSize)
{
    if (projectedWidth <= 0 || projectedPixels <= 0)
        return 1;
    return std::max(lightApparentSize * ringDistance / projectedWidth, 1.0f / projectedPixels);
}

inline float ringShadowTextureLod(float textureWidth, float footprint)
{
    float maxLod = std::log2(textureWidth);
    // The final mip bleeds across nearly parallel ring-plane intersections.
    if (maxLod > 1)
        maxLod -= 1;
    return std::min(std::log2(std::max(footprint * textureWidth, 1.0f)), maxLod);
}

} // namespace celestia::render
