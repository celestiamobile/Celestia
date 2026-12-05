// Copyright (C) 2001-present, Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "galaxydata.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

#include <celengine/galaxyform.h>
#include <celutil/color.h>

namespace celestia::render
{

namespace
{
constexpr float SpriteScaleFactor = 1.0f / 1.55f;
}

void
galaxyTextureEval(float u, float v, std::byte* pixel)
{
    float radius = std::max(0.0f, 0.9f - std::hypot(u, v));
    *pixel = static_cast<std::byte>(radius * 255.99f);
}

void
galaxyColorTextureEval(float u, float, std::byte* pixel)
{
    auto index = static_cast<int>((u * 0.5f + 0.5f) * 255.99f);
    float hue = index < 28 ? 25.0f * std::tanh(0.0615f * static_cast<float>(27 - index)) : 245.0f;
    Color::fromHSV(hue, 0.20f, 1.0f).get(std::span<std::byte, 4>(pixel, 4));
}

std::vector<GalaxySprite>
buildGalaxySprites(const engine::GalacticForm& form)
{
    std::vector<GalaxySprite> result;
    result.reserve(form.blobs.size());
    float size = std::numeric_limits<std::uint16_t>::max();
    for (std::size_t i = 0, power = 1; i < form.blobs.size(); ++i)
    {
        if ((i & power) != 0)
        {
            power <<= 1;
            size *= SpriteScaleFactor;
        }
        const auto& blob = form.blobs[i];
        Eigen::Vector3f position = blob.position * std::numeric_limits<std::int16_t>::max();
        result.push_back({ { static_cast<std::int16_t>(position.x()),
                             static_cast<std::int16_t>(position.y()),
                             static_cast<std::int16_t>(position.z()) },
                           static_cast<std::uint16_t>(size), blob.colorIndex, blob.brightness });
    }
    return result;
}

std::size_t
galaxyPointCount(std::size_t size, float detail, float minimumFeatureRatio)
{
    if (minimumFeatureRatio > 1)
        return 0;
    auto count = static_cast<std::size_t>(static_cast<float>(size) * std::clamp(detail, 0.0f, 1.0f));
    if (minimumFeatureRatio > 0)
    {
        auto power = static_cast<unsigned int>(std::log(minimumFeatureRatio) / std::log(SpriteScaleFactor));
        if (power < std::numeric_limits<int>::digits)
            count = std::min(count, static_cast<std::size_t>(1) << power);
    }
    return count;
}

} // namespace celestia::render
