// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <vector>

#include "galaxymodel.h"
#include "galaxyphotometry.h"

enum class GalaxyType;

namespace celestia::engine
{

Eigen::Vector3f galaxyLightAxes(GalaxyType, float absoluteMagnitude);
Eigen::Vector3f galaxyLightBounds(GalaxyType);
Eigen::Vector3f galaxyReferenceDirection(const Eigen::Vector3d &toSun, double radius);

// Coordinates and extinction lengths are in units of the galaxy's radius.
// The volume integral of green emission is one before internal extinction.
class GalaxyLightModel
{
public:
    explicit GalaxyLightModel(GalaxyType, const GalaxyProfile& = {});
    static Eigen::Vector3f irregularColor();

    Eigen::Vector4f sample(const Eigen::Vector3f &) const;
    Eigen::Vector3f integrate(
        const Eigen::Vector3f &origin,
        const Eigen::Vector3f &direction,
        int                    maxSteps = 128) const;
    Eigen::Vector3f projectedLight(const Eigen::Vector3f &direction, int samples = 128) const;
    GalaxyPhotometry buildPhotometry() const;

    // Disks store old/young/H-II emission columns and dust; volumes store RGB emission and dust.
    const std::vector<Eigen::Vector4f> &data() const
    {
        return voxels;
    }
    // Only after upload, when no CPU sampling or integration remains.
    void releaseRaster() { std::vector<Eigen::Vector4f>().swap(voxels); }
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
    using Components = std::array<float, 8>;
    void filteredSpheroid(float pixelWidth, Components &widths, Components &amplitudes) const;
    float spheroidRadius() const { return halfExtent.y(); }
    float spheroidDensity(float radiusSquared) const;

    static constexpr int MaxSteps = 192;

private:
    static const Eigen::Vector3f OldStars;
    static const Eigen::Vector3f YoungStars;
    static const Eigen::Vector3f HIIRegions;
    void buildIrregular(unsigned int pattern);
    float spheroidIntegral(const Eigen::Vector3f &origin, const Eigen::Vector3f &direction,
                           double start, double end) const;

    std::vector<Eigen::Vector4f>                                     voxels;
    Eigen::Vector3i                                                  dimensions;
    Eigen::Vector3f                                                  halfExtent;
    Eigen::Vector3f                                                  meanColor;
    bool                                                             dusty{ false };
    bool                                                             analytic{ false };
    bool                                                             separableDisk{ false };
    Eigen::Vector3f scaleHeights{ .035f, .02f, .012f };
    float           bulgeFraction{ 0 };
    float           diskScale{ 0 };
    Components sigma{};
    Components coefficients{};
};

} // namespace celestia::engine
