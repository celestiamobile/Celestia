// staroctree.cpp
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

#include "staroctree.h"

#include <cmath>
#include <limits>
#include <numbers>

#include <celastro/astro.h>
#include <celmath/mathlib.h>

namespace celestia::engine
{

// The version of cppcheck used by Codacy doesn't seem to detect the field initializer

StarOctreeVisibleObjectsProcessor::StarOctreeVisibleObjectsProcessor(StarHandler* starHandler, // cppcheck-suppress uninitMemberVar
                                                                     const StarOctree::PointType& obsPosition,
                                                                     std::span<const PlaneType, 5> frustumPlanes,
                                                                     float minimumIrradiance,
                                                                     DistantStarFilter distantFilter) :
    m_starHandler(starHandler),
    m_obsPosition(obsPosition),
    m_frustumPlanes(frustumPlanes),
    m_minimumIrradiance(minimumIrradiance)
{
    for (int i = 0; i < 5; ++i)
        m_projectedRadiusFactors[i] = m_frustumPlanes[i].normal().cwiseAbs().sum();

    if (minimumIrradiance > 0.0f)
    {
        constexpr double tenParsecsInLy = 10.0 * astro::LY_PER_PARSEC<double>;
        constexpr double lumScale = static_cast<double>(astro::SOLAR_IRRADIANCE_AT_TEN_PARSECS) * tenParsecsInLy * tenParsecsInLy;
        // Keep a tiny conservative margin so boundary-rounded stars still take the exact path.
        constexpr double scale = (1.0 - 1.0e-5) / lumScale;
        m_minLumPerLySq = minimumIrradiance * scale;
        if (distantFilter.minimumIrradiance > minimumIrradiance)
        {
            // Keep stars whose float distance rounds back to the nearby boundary.
            const float range = std::nextafter(distantFilter.distance, std::numeric_limits<float>::infinity());
            m_distantRangeSq = range * range;
            m_visualLumPerLySq = distantFilter.minimumIrradiance * scale;
        }
    }
}

bool
StarOctreeVisibleObjectsProcessor::checkNode(const StarOctree::PointType& center,
                                             float size,
                                             float factor)
{
    // See if this node lies within the view frustum

    // Test the cubic octree node against each one of the five
    // planes that define the infinite view frustum.
    for (unsigned int i = 0; i < 5; ++i)
    {
        if (m_frustumPlanes[i].signedDistance(center) < -m_projectedRadiusFactors[i] * size)
            return false;
    }

    // Compute the distance to node; this is equal to the distance to
    // the cellCenterPos of the node minus the boundingRadius of the node, scale * SQRT3.
    // Node factors remain catalog absolute magnitudes; compare their maximum
    // possible irradiance with the same threshold used for individual stars.
    if (float minDistance = (m_obsPosition - center).norm() - size * std::numbers::sqrt3_v<float>;
        !(minDistance <= 0.0f
          || astro::absMagToIrradiance(factor, astro::lightYearsToKilometers(minDistance)) >= m_minimumIrradiance))
        return false;

    m_minNodeLum = 0.0;
    m_minVisualLum = 0.0;
    if (m_minimumIrradiance > 0.0f)
    {
        // Clamp in catalog coordinates so the lower bound uses the same
        // floating-point subtraction as the final star distance.
        Eigen::Vector3f halfSize = Eigen::Vector3f::Constant(size);
        Eigen::Vector3f nearestPoint = m_obsPosition.cwiseMax(center - halfSize).cwiseMin(center + halfSize);
        if (float minStarDistSq = (m_obsPosition - nearestPoint).squaredNorm();
            minStarDistSq > MAX_STAR_ORBIT_RADIUS * MAX_STAR_ORBIT_RADIUS)
        {
            m_minNodeLum = m_minLumPerLySq * static_cast<double>(minStarDistSq);
            if (minStarDistSq > m_distantRangeSq)
                m_minVisualLum = m_visualLumPerLySq * minStarDistSq;
        }
    }

    return true;
}

StarOctreeCloseObjectsProcessor::StarOctreeCloseObjectsProcessor(StarHandler* starHandler,
                                                                 const StarOctree::PointType& obsPosition,
                                                                 float boundingRadius) :
    m_starHandler(starHandler),
    m_obsPosition(obsPosition),
    m_boundingRadius(boundingRadius),
    m_radiusSquared(math::square(boundingRadius))
{
}

bool
StarOctreeCloseObjectsProcessor::checkNode(const StarOctree::PointType& center,
                                           float size,
                                           float /* factor */) const
{
    // Compute the distance to node; this is equal to the distance to
    // the cellCenterPos of the node minus the boundingRadius of the node, scale * SQRT3.
    float nodeDistance = (m_obsPosition - center).norm() - size * std::numbers::sqrt3_v<float>;
    return nodeDistance <= m_boundingRadius;
}

void
StarOctreeCloseObjectsProcessor::process(const Star& obj) const
{
    StarOctree::PointType offset = m_obsPosition - obj.getPosition();
    if (offset.squaredNorm() < m_radiusSquared)
    {
        float distance = offset.norm();
        float irradiance = obj.getApparentIrradiance(distance);

        m_starHandler->process(obj, distance, irradiance);
    }
}

} // end namespace celestia::engine
