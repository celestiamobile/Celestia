// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace celestia::render::webgpu
{

struct EclipseShadow
{
    std::array<float, 4> texGenS{};
    std::array<float, 4> texGenT{};
    std::array<float, 4> falloffDepth{};
};

struct EclipseShadows
{
    std::array<EclipseShadow, 4> shadows;

    std::uint32_t activeSpan() const
    {
        for (auto count = shadows.size(); count > 0; --count)
            if (shadows[count - 1].falloffDepth[1] > 0)
                return static_cast<std::uint32_t>(count);
        return 0;
    }

    bool valid() const
    {
        return std::ranges::all_of(shadows, [](const auto& shadow)
        {
            auto finite = [](const auto& values)
            {
                return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
            };
            return finite(shadow.texGenS) && finite(shadow.texGenT) && finite(shadow.falloffDepth) &&
                shadow.falloffDepth[0] <= 0 && shadow.falloffDepth[1] >= 0 && shadow.falloffDepth[1] <= 1;
        });
    }
};

struct RingShadowParameters
{
    std::array<float, 16> ringFromSpace{
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
    };
    std::array<float, 4> geometry{ 0, 1, 0, 0 };
    std::array<float, 4> light{ 0, 1, 0, 0 };

    bool valid() const
    {
        auto finite = [](const auto& values)
        {
            return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
        };
        return finite(ringFromSpace) && finite(geometry) && finite(light) &&
            geometry[3] >= 0 &&
            (geometry[2] == 0 || (geometry[0] > 0 && geometry[1] > geometry[0] &&
             light[0] * light[0] + light[1] * light[1] + light[2] * light[2] > 0));
    }
};

struct AdditionalLight
{
    std::array<float, 4> direction{ 0, 0, 1, 0 };
    std::array<float, 4> color{};
    std::array<float, 4> modelDirection{ 0, 1, 0, 0 };
    EclipseShadows eclipses;
    RingShadowParameters rings;

    bool valid() const
    {
        auto finite = [](const auto& values)
        {
            return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
        };
        return finite(direction) && finite(color) && finite(modelDirection) &&
            direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2] > 0 &&
            eclipses.valid() && rings.valid();
    }
};

static_assert(sizeof(EclipseShadows) == 192);
static_assert(sizeof(RingShadowParameters) == 96);
static_assert(sizeof(AdditionalLight) == 336);

} // namespace celestia::render::webgpu
