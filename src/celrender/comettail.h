// Copyright (C) 2001-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <vector>

#include <Eigen/Core>

namespace celestia::render
{

struct CometTailGeometry
{
    struct Vertex
    {
        Eigen::Vector3f point;
        Eigen::Vector3f normal;
        float brightness;
    };

    static constexpr int MaxPoints = 120;
    static constexpr int MaxSlices = 48;

    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;

    void compute(const Eigen::Vector3f& antiSolarDirection, float bodyRadius,
                 float tailLength, float discSizeInPixels);
};

float cometDustTailLength(float distanceToSun, float radius);
float cometTailFade(float irradiance);

} // namespace celestia::render
