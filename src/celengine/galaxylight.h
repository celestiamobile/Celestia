// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <vector>

enum class GalaxyType;

namespace celestia::engine
{

class GalacticForm;

Eigen::Vector3f galaxyLightAxes(GalaxyType, bool customTemplate);

// Coordinates and extinction lengths are in units of the galaxy's radius.
// The volume integral of green emission is one before internal extinction.
class GalaxyLightModel
{
public:
    GalaxyLightModel(const GalacticForm &, GalaxyType, bool customTemplate = false);

    Eigen::Vector4f sample(const Eigen::Vector3f &, float stellarWeight = 1) const;
    Eigen::Vector3f integrate(
        const Eigen::Vector3f &origin,
        const Eigen::Vector3f &direction,
        int                    maxSteps                    = 128,
        float                  stellarCompletenessDistance = 0) const;
    Eigen::Vector3f projectedLight(const Eigen::Vector3f &direction, int samples = 128) const;
    Eigen::Vector3f distantLight(const Eigen::Vector3f &direction);

    // Disks store old/young/H-II emission columns and dust; volumes store RGB emission and dust.
    const std::vector<Eigen::Vector4f> &data() const
    {
        return voxels;
    }
    const Eigen::Vector3i &size() const
    {
        return dimensions;
    }
    const Eigen::Vector3f &bounds() const
    {
        return halfExtent;
    }
    const Eigen::Vector3f &color() const
    {
        return meanColor;
    }
    bool hasExtinction() const
    {
        return dusty;
    }
    bool isAnalytic() const
    {
        return analytic;
    }
    bool isSeparableDisk() const
    {
        return separableDisk;
    }
    const Eigen::Vector3f &diskScaleHeights() const
    {
        return scaleHeights;
    }
    float diskBulgeFraction() const
    {
        return bulgeFraction;
    }
    const Eigen::Vector2f &diskBulgeCoefficients() const
    {
        return bulgeCoefficients;
    }

    static constexpr int                  MaxSteps = 192;
    static constexpr std::array<float, 3> EllipticalSigma{ .045f, .14f, .32f };
    static Eigen::Vector3f                ellipticalCoefficients();

private:
    static constexpr int AzimuthSamples     = 16;
    static constexpr int InclinationSamples = 9;

    std::vector<Eigen::Vector4f>                                     voxels;
    Eigen::Vector3i                                                  dimensions;
    Eigen::Vector3f                                                  halfExtent;
    Eigen::Vector3f                                                  meanColor;
    std::array<Eigen::Vector3f, AzimuthSamples * InclinationSamples> distant{};
    std::array<bool, AzimuthSamples * InclinationSamples>            distantReady{};
    bool                                                             dusty{ false };
    bool                                                             analytic{ false };
    bool                                                             separableDisk{ false };
    Eigen::Vector3f scaleHeights{ .035f, .02f, .012f };
    float           bulgeFraction{ 0 };
    Eigen::Vector2f bulgeCoefficients{ Eigen::Vector2f::Zero() };
};

} // namespace celestia::engine
