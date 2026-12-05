// Copyright (C) 2001-present, Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace celestia::engine { class GalacticForm; }

namespace celestia::render
{

struct GalaxySprite
{
    std::array<std::int16_t, 3> position;
    std::uint16_t size;
    std::uint8_t colorIndex;
    std::uint8_t brightness;
};

std::vector<GalaxySprite> buildGalaxySprites(const engine::GalacticForm&);
std::size_t galaxyPointCount(std::size_t size, float detail, float minimumFeatureRatio);
void galaxyTextureEval(float u, float v, std::byte* pixel);
void galaxyColorTextureEval(float u, float v, std::byte* pixel);

} // namespace celestia::render
