// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include <Eigen/Core>

enum class GalaxyType;

namespace celestia::engine
{

struct GalaxyProfile;

inline constexpr int GalaxyAzimuthSamples = 16;
inline constexpr int GalaxyInclinationSamples = 9;

inline Eigen::Vector3f
galaxySampleDirection(int x, int y)
{
    float mu = static_cast<float>(y) / (GalaxyInclinationSamples - 1);
    mu *= mu;
    float phi = 2 * std::numbers::pi_v<float> * x / GalaxyAzimuthSamples;
    float r = std::sqrt(1 - mu * mu);
    return { r * std::cos(phi), mu, r * std::sin(phi) };
}

template<typename Sample>
Eigen::Vector3f
interpolateGalaxyLight(const Eigen::Vector3f& direction, Sample value)
{
    Eigen::Vector3f view = direction.normalized();
    float phi = std::atan2(view.z(), view.x()) / (2 * std::numbers::pi_v<float>);
    float x = (phi - std::floor(phi)) * GalaxyAzimuthSamples;
    float y = std::sqrt(std::clamp(std::abs(view.y()), 0.0f, 1.0f)) * (GalaxyInclinationSamples - 1);
    int ix = static_cast<int>(x) % GalaxyAzimuthSamples;
    int next = (ix + 1) % GalaxyAzimuthSamples;
    int iy = std::min(static_cast<int>(y), GalaxyInclinationSamples - 2);
    float tx = x - std::floor(x);
    float ty = y - iy;
    return (1 - ty) * ((1 - tx) * value(ix, iy) + tx * value(next, iy))
           + ty * ((1 - tx) * value(ix, iy + 1) + tx * value(next, iy + 1));
}

struct GalaxyPhotometry
{
    float samples[GalaxyAzimuthSamples * GalaxyInclinationSamples][3];

    Eigen::Vector3f light(const Eigen::Vector3f&) const;
    static const GalaxyPhotometry* find(GalaxyType, const GalaxyProfile&);
};

} // namespace celestia::engine
