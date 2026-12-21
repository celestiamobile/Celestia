// radiometry.h
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <span>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celutil/color.h>

namespace celestia::engine::detail
{

inline constexpr std::array<float, 3> StarLimbDarkening{ 0.56f, 0.61f, 0.72f };

// The PSF integrates Vega-normalized irradiance over 96-DPI logical pixels.
// Resolved reference surfaces use the same units, not SI radiance. Textures
// modulate the reference surface without automatic average normalization.
inline float
discMeanRadiance(float irradiance, float radiusInLogicalPixels)
{
    return irradiance / (std::numbers::pi_v<float> * radiusInLogicalPixels * radiusInLogicalPixels);
}

inline float
limbDarkeningNormalization(float coefficient)
{
    return 1.0f / (1.0f - coefficient / 3.0f);
}

// Conventional V-band zero-magnitude illuminance (2.54e-6 lux) approximates
// photopic calibration; an exact conversion would require emission spectra.
inline float
luminanceToSceneRadiance(float luminance, float logicalPixelAngularWidth)
{
    double width = logicalPixelAngularWidth;
    return static_cast<float>(luminance * width * width / 2.54e-6);
}

inline float
emittedDiscIrradiance(float luminance, float radius, double distance)
{
    float angularRadius = static_cast<float>(radius / std::max(distance, static_cast<double>(radius)));
    return std::numbers::pi_v<float> * luminanceToSceneRadiance(luminance, angularRadius);
}

inline std::optional<float>
globularLuminosity(double logReferenceIrradiance)
{
    if (!std::isfinite(logReferenceIrradiance))
        return std::nullopt;
    double luminosity = std::exp(logReferenceIrradiance) *
                        astro::LY_PER_10PARSEC * astro::LY_PER_10PARSEC;
    if (!std::isfinite(luminosity) || luminosity > std::numeric_limits<float>::max())
        return std::nullopt;
    return static_cast<float>(luminosity);
}

// Area integral of King's (1962, Eq. 14) projected profile
// (1 / sqrt(1 + (r / rc)^2) - edge)^2, truncated at the tidal radius.
inline double
globularProfileArea(double coreRadius, double tidalRadius)
{
    double ratio = tidalRadius / coreRadius;
    double edge = 1.0 / std::sqrt(1.0 + ratio * ratio);
    return std::numbers::pi * coreRadius * coreRadius *
           (std::log1p(ratio * ratio) - (1.0 - edge) * (3.0 - edge));
}

// Limit the expected central star density to one sprite per logical pixel.
// Overlapping faint sprites lose light to rounding in an RGBA16F blend target.
inline float
globularResolutionBudget(float projectedRadius, float kingRatio)
{
    double peak = 1.0 - 1.0 / std::hypot(1.0, kingRatio);
    double area = globularProfileArea(projectedRadius / kingRatio, projectedRadius);
    return static_cast<float>(area / (peak * peak));
}

inline float
reflectedLuminosity(float luminosity, float distance, float radius, float geometricAlbedo)
{
    double ratio = static_cast<double>(radius) / distance;
    return static_cast<float>(luminosity * geometricAlbedo * ratio * ratio);
}

inline float
geometricAlbedoScale(float geometricAlbedo, float lunarLambert)
{
    return geometricAlbedo * 3.0f / (2.0f + lunarLambert);
}

inline double
lunarWeight(double phase, float lunarLambert)
{
    double degrees = phase * 180.0 / std::numbers::pi;
    return lunarLambert * std::max(0.0, 1.0 + degrees *
        (-0.019 + degrees * (0.242e-3 - degrees * 1.46e-6)));
}

// Disc-integrated phase law for the shader's Lambert/Lommel-Seeliger mixture.
inline float
reflectedPhase(double cosPhase, float lunarLambert)
{
    if (cosPhase >= 1.0)
        return 1.0f;
    if (cosPhase <= -1.0)
        return 0.0f;

    double phase = std::acos(cosPhase);
    double weight = lunarWeight(phase, lunarLambert);
    double lambert = (std::sin(phase) + (std::numbers::pi - phase) * cosPhase) / std::numbers::pi;
    double lommelSeeliger = 1.0 - std::sin(phase / 2.0) * std::tan(phase / 2.0)
                                  * std::log(1.0 / std::tan(phase / 4.0));
    return static_cast<float>(std::max(0.0, (2.0 * lambert * (1.0 - weight)
                                           + 3.0 * lommelSeeliger * weight) / (2.0 + lunarLambert)));
}

// At opposition the reflected fraction of incident light is Ag * (R/d)^2.
// Keep off-screen reflectors down to about 1/20 of full moonlight on Earth.
inline float
planetshineRange(float geometricAlbedo)
{
    return std::sqrt(std::max(0.f, geometricAlbedo) / 1.0e-7f);
}

float planetshinePhase(double radiusOverDistance, double cosPhase, float lunarLambert);
float planetshineTint(Color surface, Color star, bool srgb, Color& tint);
float planetshineVisibility(const Eigen::Vector3d& fromParent, const Eigen::Vector3d& fromStar,
                            double radius, double parentRadius, double starRadius);

// Schleicher's Halley-Marcus dust phase function, normalized at quadrature.
// https://asteroid.lowell.edu/comet/dustphase/details
inline float
cometDustPhase(double cosPhase)
{
    cosPhase = std::clamp(cosPhase, -1.0, 1.0);
    double degrees = std::acos(cosPhase) * 180.0 / std::numbers::pi;
    if (degrees < 42.0)
        return static_cast<float>(1.8604 * std::pow(10.0, degrees * (0.000177 * degrees - 0.01807)));

    auto lobe = [cosPhase](double g)
    {
        // Scattering angle is the supplement of the Sun-comet-observer angle.
        double ratio = (1.0 + g * g) / (1.0 + g * g + 2.0 * g * cosPhase);
        return ratio * std::sqrt(ratio);
    };
    return static_cast<float>((0.95 * lobe(0.9) + 0.05 * lobe(-0.6) + 0.01) / 1.01);
}

struct CometDustLight
{
    Eigen::Vector3d toNucleus;
    float luminosity;
};

// Evaluate both rays at the dust sample. Near forward scattering, even a few
// degrees of parallax along the tail can halve the scattered light.
inline float
cometDustIrradiance(std::span<const CometDustLight> lights,
                    const Eigen::Vector3d& observerToNucleus,
                    const Eigen::Vector3d& offset)
{
    Eigen::Vector3d viewDir = (observerToNucleus + offset).normalized();
    double irradiance = 0.0;
    for (const auto& light : lights)
    {
        Eigen::Vector3d fromStar = light.toNucleus + offset;
        double distance = fromStar.norm();
        if (distance == 0.0)
            continue;

        double distanceAU = astro::kilometersToAU(distance);
        double cosPhase = fromStar.dot(viewDir) / distance;
        irradiance += light.luminosity * cometDustPhase(cosPhase) / (distanceAU * distanceAU);
    }
    return static_cast<float>(irradiance);
}

inline double
cometTriangleFlux(const Eigen::Vector3d& a, const Eigen::Vector3d& b, const Eigen::Vector3d& c,
                  double fa, double fb, double fc)
{
    // Strip connectors repeat a vertex. A fused cross product can leave a
    // rounding residual for equal edges, so reject them before integration.
    if (b == c)
        return 0.0;

    // Van Oosterom and Strackee (1983). Local edges preserve small distant facets.
    Eigen::Vector3d normal = (b - a).cross(c - a);
    double determinant = std::abs(a.dot(normal));
    if (determinant == 0.0)
        return 0.0;

    double la = a.norm();
    double lb = b.norm();
    double lc = c.norm();
    double denominator = la * lb * lc + a.dot(b) * lc + b.dot(c) * la + c.dot(a) * lb;
    double omega = 2.0 * std::atan2(determinant, denominator);
    double longest2 = std::max({ (b - a).squaredNorm(), (c - b).squaredNorm(), (a - c).squaredNorm() });
    double nearest = std::min({ la, lb, lc });
    if (longest2 < 0.001 * nearest * nearest)
        return omega * (fa + fb + fc) / 3.0;

    // Integrate linear brightness over the facet with dOmega = h dA / r^3.
    // Since grad(1/r) = -x/r^3, its first moment reduces to three edge
    // integrals of 1/r, avoiding subdivision even at the apex.
    auto edge = [](const Eigen::Vector3d& delta, double sum) -> Eigen::Vector3d
    {
        double length = delta.norm();
        return delta * (2.0 * std::atanh(std::min(length / sum, 1.0 - 1e-15)) / length);
    };
    double area2 = normal.norm();
    normal /= area2;
    Eigen::Vector3d gradient = normal.cross((fc - fa) * (b - a) - (fb - fa) * (c - a)) / area2;
    Eigen::Vector3d boundary = edge(b - a, la + lb) + edge(c - b, lb + lc) + edge(a - c, lc + la);
    double flux = omega * (fa - gradient.dot(a)) - (determinant / area2) * gradient.dot(boundary.cross(normal));
    return std::clamp(flux, omega * std::min({ fa, fb, fc }), omega * std::max({ fa, fb, fc }));
}

// Incident solar-at-1-AU units to scene radiance for a unit Lambert reflector.
inline float
reflectedRadianceScale(float logicalPixelAngularWidth)
{
    static const float solarIrradiance = astro::lumToIrradiance(1.0f, astro::AUtoKilometers(1.0f));
    return solarIrradiance * logicalPixelAngularWidth * logicalPixelAngularWidth / std::numbers::pi_v<float>;
}

} // namespace celestia::engine::detail
