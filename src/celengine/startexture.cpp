// Copyright (C) 2026-present, Celestia Development Team
// Split from render.cpp, Copyright (C) 2001-present, Celestia Development Team.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "startexture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace celestia::engine
{

Image buildLegacyStarTexture(bool glare)
{
    unsigned int log2size = glare ? 9 : 8;
    unsigned int size = 1U << log2size;
    Image image(PixelFormat::sLuminance, size, size, log2size + 1);
    for (unsigned int mip = 0; mip <= log2size; ++mip)
    {
        unsigned int levelSize = 1U << (log2size - mip);
        float power = std::exp2(static_cast<float>(log2size - mip));
        float sigma = power * 0.3f / 2.3548f;
        float isig2 = 1.0f / (2.0f * sigma * sigma);
        constexpr auto sfactor = static_cast<float>(0.5 * std::numbers::sqrt2 * std::numbers::inv_sqrtpi);
        float s = sfactor / sigma;
        float center = static_cast<float>(levelSize - 1U) * 0.5f;
        auto* pixel = image.getMipLevel(mip);
        for (unsigned int i = 0; i < levelSize; ++i)
        {
            float y = static_cast<float>(i) - center;
            for (unsigned int j = 0; j < levelSize; ++j)
            {
                float x = static_cast<float>(j) - center;
                float value = glare ? std::pow(0.66f, std::hypot(x, y) * (25.0f / power)) :
                    s * std::exp(-(x * x + y * y) * isig2) * power;
                constexpr float colorScale = 0x1.fffffep+7f;
                *pixel++ = static_cast<std::byte>(colorScale * std::min(value, 1.0f));
            }
        }
    }
    return image;
}

} // namespace celestia::engine
