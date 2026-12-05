// Copyright (C) 2001-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "comettail.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celmath/mathlib.h>
#include <celutil/indexlist.h>

namespace celestia::render
{

float cometDustTailLength(float distanceToSun, float radius)
{
    // Preserve the legacy activity estimate and its sungrazer distance clamp.
    return (1.0e8f / std::max(distanceToSun, 1.0e7f)) * (radius / 5.0f) * 1.0e7f;
}

float cometTailFade(float irradiance)
{
    if (irradiance <= 0)
        return 0;
    float fadeDistance = 1.0f / (astro::AUtoKilometers(5.0f) * std::sqrt(irradiance));
    return 0.5f * (1.0f - std::tanh(fadeDistance - 1.0f / fadeDistance));
}

void
CometTailGeometry::compute(const Eigen::Vector3f& sunDir, float bodyRadius,
                          float dustTailLength, float discSizeInPixels)
{
    float lod = std::clamp(discSizeInPixels / 1000.0f, 0.2f, 1.0f);
    auto nTailPoints = static_cast<int>(MaxPoints * lod);
    auto nTailSlices = static_cast<int>(MaxSlices * lod);
    vertices.resize(nTailPoints * nTailSlices);
    indices.resize(util::IndexListCapacity(nTailSlices, nTailPoints));
    std::array<Eigen::Vector3f, MaxPoints> cometPoints;
    float dustTailRadius = dustTailLength * 0.1f;
    Eigen::Vector3f origin = -sunDir * (bodyRadius * 100);
    for (int i = 0; i < nTailPoints; ++i)
    {
        float alpha = static_cast<float>(i) / static_cast<float>(nTailPoints);
        alpha *= alpha;
        cometPoints[i] = origin + sunDir * (dustTailLength * alpha);
    }

    Eigen::Vector3f v = (cometPoints[1] - cometPoints[0]).normalized();
    Eigen::Vector3f u = v.unitOrthogonal();
    Eigen::Vector3f w = u.cross(v);
    for (int i = 0; i < nTailPoints; ++i)
    {
        float brightness = 1.0f - static_cast<float>(i) / static_cast<float>(nTailPoints - 1);
        Eigen::Vector3f v0, v1;
        float w0, w1;
        if (i == 0)
        {
            v0 = (cometPoints[1] - cometPoints[0]).normalized();
            v1 = v0;
            w0 = 1.0f;
            w1 = 0.0f;
        }
        else
        {
            v0 = cometPoints[i] - cometPoints[i - 1];
            float sectionLength = v0.norm();
            v0.normalize();
            if (i == nTailPoints - 1)
                v1 = v0;
            else
            {
                v1 = (cometPoints[i + 1] - cometPoints[i]).normalized();
                Eigen::Quaternionf q = Eigen::Quaternionf::FromTwoVectors(v0, v1);
                Eigen::Matrix3f rot = q.toRotationMatrix();
                u = rot * u;
                v = rot * v;
                w = rot * w;
            }
            float dr = dustTailRadius / static_cast<float>(nTailPoints) / sectionLength;
            w0 = std::atan(dr);
            float d = std::sqrt(1.0f + w0 * w0);
            w1 = 1.0f / d;
            w0 /= d;
        }
        float radius = static_cast<float>(i) / static_cast<float>(nTailPoints) * dustTailRadius;
        for (int j = 0; j < nTailSlices; ++j)
        {
            float theta = 2.0f * std::numbers::pi_v<float> * static_cast<float>(j) /
                          static_cast<float>(nTailSlices);
            float s, c;
            math::sincos(theta, s, c);
            auto& vertex = vertices[i * nTailSlices + j];
            vertex.normal = (u * (s * w1) + w * (c * w1) + v * w0).normalized();
            vertex.point = cometPoints[i] + u * (s * radius) + w * (c * radius);
            vertex.brightness = brightness;
        }
    }
    util::BuildIndexList(static_cast<std::uint16_t>(nTailPoints - 1),
                         static_cast<std::uint16_t>(nTailSlices), indices.data());
}

} // namespace celestia::render
