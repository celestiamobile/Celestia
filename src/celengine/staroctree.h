// C++ Interface: staroctree
//
// Description:
//
// Copyright (C) 2005-2009, Celestia Development Team
// Original version by Toti <root@totibox>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/star.h>
#include <celengine/octree.h>

namespace celestia::engine
{

using StarOctree = StaticOctree<Star, float>;
// Callbacks receive distance in light years and Vega-normalized visual irradiance.
using StarHandler = OctreeProcessor<Star, float>;

inline float starLuminosityBound(const Star& star)
{
    // Neither orbital motion nor negative extinction is bounded by catalog luminosity.
    constexpr float unbounded = std::numeric_limits<float>::infinity();
    if (star.getOrbit() || !(star.getExtinction() >= 0.0f))
        return unbounded;

    double luminosity = star.getLuminosityDouble();
    if (!(luminosity <= std::numeric_limits<float>::max()))
        return unbounded;
    return std::nextafter(static_cast<float>(luminosity), unbounded);
}

struct DistantStarFilter
{
    float distance{ 0.0f };
    float minimumIrradiance{ 0.0f };
};

// Frustum tests are node-level; callbacks may receive stars outside the view.
// Nearby orbiting stars may be below the irradiance limit so their precise
// distances can be checked by the callback.
class StarOctreeVisibleObjectsProcessor
{
public:
    using PlaneType = Eigen::Hyperplane<float, 3>;

    StarOctreeVisibleObjectsProcessor(StarHandler*,
                                      const StarOctree::PointType&,
                                      std::span<const PlaneType, 5>,
                                      float minimumIrradiance,
                                      DistantStarFilter = {});

    bool checkNode(const StarOctree::PointType&, float, float);
    bool checkLuminosity(float maximum) const
    {
        return maximum >= m_minNodeLum && maximum >= m_minVisualLum;
    }

    inline void process(const Star& obj) const
    {
        if (obj.getLuminosityDouble() < m_minNodeLum && obj.getExtinction() >= 0.0f)
            return;

        // Orbiting stars may brighten when evaluated at their true position.
        if (obj.getLuminosityDouble() < m_minVisualLum && obj.getExtinction() >= 0.0f && !obj.getOrbit())
            return;

        float distSq = (m_obsPosition - obj.getPosition()).squaredNorm();
        if (obj.getExtinction() == 0.0f && obj.getLuminosityDouble() < m_minLumPerLySq * static_cast<double>(distSq))
        {
            if (distSq >= MAX_STAR_ORBIT_RADIUS * MAX_STAR_ORBIT_RADIUS || !obj.getOrbit())
                return;
        }

        float distance = std::sqrt(distSq);
        float irradiance = obj.getApparentIrradiance(distance);

        if (irradiance >= m_minimumIrradiance || (distance < MAX_STAR_ORBIT_RADIUS && obj.getOrbit()))
            m_starHandler->process(obj, distance, irradiance);
    }

private:
    // Maximum expected orbital radius for stars in light years. We will always
    // render stars with orbits that are closer than MAX_STAR_ORBIT_RADIUS.
    static constexpr float MAX_STAR_ORBIT_RADIUS = 1.0f;

    StarHandler* m_starHandler;
    StarOctree::PointType m_obsPosition;
    std::span<const PlaneType, 5> m_frustumPlanes;
    std::array<float, 5> m_projectedRadiusFactors;
    float m_minimumIrradiance;
    float m_distantRangeSq{ 0.0f };
    double m_visualLumPerLySq{ 0.0 };
    double m_minVisualLum{ 0.0 };
    double m_minNodeLum{ 0.0 };
    double m_minLumPerLySq{ 0.0 };
};

class StarOctreeCloseObjectsProcessor
{
public:
    StarOctreeCloseObjectsProcessor(StarHandler*,
                                    const StarOctree::PointType&,
                                    float);

    bool checkNode(const StarOctree::PointType&, float, float) const;
    void process(const Star&) const;

private:
    StarHandler* m_starHandler;
    StarOctree::PointType m_obsPosition;
    float m_boundingRadius;
    float m_radiusSquared;
};

} // end namespace celestia::engine
