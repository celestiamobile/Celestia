// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <Eigen/Core>

namespace celestia::render
{

struct GlobularBlob
{
    Eigen::Vector3f position;
    float radius_2d;
    std::uint8_t colorIndex;
};

struct GlobularFormData
{
    std::vector<GlobularBlob> gblobs;
};

inline constexpr float GlobularSpriteScale = 1.0f / 1.25f;

float globularRelativeStarDensity(float eta, float rRatio);
void globularCenterTextureEval(float u, float v, float rRatio, std::byte* pixel);
void globularColorTextureEval(float u, float v, std::byte* pixel);
void globularStarTextureEval(float u, float v, std::byte* pixel);
void buildGlobularForm(GlobularFormData&, float concentration);
int globularSpriteCount(const GlobularFormData&, float detail, float starSize, float minimumFeatureSize);

} // namespace celestia::render
