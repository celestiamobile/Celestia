// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <vector>

#include <Eigen/Core>

struct Atmosphere;

namespace celestia::engine
{

// Inputs to the transfer tables, independent of observer and light.
// Coefficients are in inverse kilometres; heights and radii in kilometres.
struct ScatteringMedium
{
    ScatteringMedium(const Atmosphere&, float planetRadius, float shellHeight);

    Eigen::Array3f rayleigh;
    Eigen::Array3f mie;
    float asymmetry;
    Eigen::Array3f gasAbsorption;
    Eigen::Array3f mieAbsorption;
    float gasHeight;
    float mieHeight;
    float radius;
    float height;

    bool operator==(const ScatteringMedium&) const noexcept;
};

constexpr int ScatterLutSize = 32;
// RGB diffuse return and angular weight, followed by one ground irradiance row.
constexpr int ScatterLutRows = ScatterLutSize + 1;
using ScatterLut = std::array<std::array<float, 4>, ScatterLutSize * ScatterLutRows>;

constexpr int TransmissionSize = 128;
using TransmissionLut = std::vector<std::array<float, 4>>;

float schlickParameter(float asymmetry);
double minimumBeamDistance(const Eigen::Vector3d& planet, double outerRadius,
                           const Eigen::Vector3d& sun, double sunRadius);
Eigen::Array3f solarBeamTransmission(const ScatteringMedium&, double altitude, double solarCosine,
                                    double apparentRadius, bool eclipseShadows);
TransmissionLut computeSolarTransmission(const ScatteringMedium&);
ScatterLut computeMultipleScattering(const ScatteringMedium&, const TransmissionLut&);

} // namespace celestia::engine
