// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

struct Atmosphere;
class Body;

namespace celestia::render
{

float atmosphereMagnitudeReduction(const Body&, const Eigen::Vector3f& center,
                                   const Eigen::Vector3f& sun, double time);

class LegacyAtmosphereGeometry
{
public:
    static constexpr int MaxHorizonRings = 6;
    static constexpr int WithinAtmosphereRings = 12;
    static constexpr int MaxSkyRings = MaxHorizonRings + WithinAtmosphereRings;
    static constexpr int MaxSkySlices = 180;
    static constexpr int MinSkySlices = 30;
    static constexpr int MaxVertices = MaxSkySlices * (MaxSkyRings + 1);

    struct Vertex
    {
        std::array<float, 3> position;
        std::array<std::uint8_t, 4> color;
    };

    void compute(const Atmosphere&, bool hasLights, const Eigen::Vector3f& center,
                 const Eigen::Quaternionf& orientation, const Eigen::Vector3f& semiAxes,
                 const Eigen::Vector3f& sunDirection, float thicknessInPixels, bool lit, bool linear);

    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;

private:
    struct SkyContourPoint
    {
        Eigen::Vector3f v;
        Eigen::Vector3f eyeDir;
        float centerDist;
        float eyeDist;
        float cosSkyCapAltitude;
    };

    std::vector<SkyContourPoint> m_skyContour;
};

} // namespace celestia::render
