// lightenv.h
//
// Structures that describe the lighting environment for rendering objects
// in Celestia.
//
// Copyright (C) 2006, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include <celutil/color.h>
#include <Eigen/Core>
#include <Eigen/Geometry>
#include <memory>
#include <utility>

namespace celestia::engine { struct EclipseProfile; }

constexpr inline unsigned int MaxLights = 8;

class Body;
struct RingSystem;

struct DirectionalLight
{
    Color color;
    float irradiance{ 0.0f };
    Eigen::Vector3f direction_eye{ Eigen::Vector3f::UnitZ() };
    Eigen::Vector3f direction_obj{ Eigen::Vector3f::UnitZ() };

    // Required for eclipse shadows only--may be able to use
    // distance instead of position.
    Eigen::Vector3d position{ Eigen::Vector3d::Zero() };  // position relative to the lit object
    float apparentSize{ 0.0f };
    bool castsShadows{ false };
    unsigned int sourceIndex{};
    Eigen::Vector3f atmosphericTint{ Eigen::Vector3f::Ones() };
    Eigen::Vector3d observerRelativePosition{ Eigen::Vector3d::Zero() };
};

struct EclipseShadow
{
    void setRadii(double radius, double axialDistance, double angularRadius)
    {
        casterRadius = static_cast<float>(radius);
        sourceRadius = static_cast<float>(axialDistance * angularRadius);
        sunAngularRadius = static_cast<float>(angularRadius);
    }

    bool modelProfileFits() const
    {
        // The planar profile puts outer contact at R + d sin(a), rather
        // than (R + d sin(a)) / cos(a). Limit the shift to 2% of a solar radius.
        const double sine = sunAngularRadius;
        const double cosine = std::sqrt(std::max(0.0, 1.0 - sine * sine));
        return (casterRadius + sourceRadius) * (1.0 - cosine) <= 0.02 * sourceRadius * cosine;
    }

    std::pair<double, double> setAxis(const Eigen::Vector3d& displacement, const Eigen::Vector3d& unitDirection)
    {
        // Remove the large axial component before rounding to model precision.
        const double axialDistance = -displacement.dot(unitDirection);
        const Eigen::Vector3d offset = displacement + unitDirection * axialDistance;
        origin = offset.cast<float>();
        direction = unitDirection.cast<float>();
        return { axialDistance, offset.norm() };
    }

    std::pair<double, double> setModelAxis(const Eigen::Vector3d& displacement, const Eigen::Vector3d& source)
    {
        // Compare both apparent discs in the caster plane along the
        // receiver's sightline, including when the caster is near the star.
        return setAxis(displacement, -source.normalized());
    }

    static double centralAngularScale(const Eigen::Vector3d& axes, const Eigen::Vector3d& sightline,
                                      double scale, double radius)
    {
        // The projected ellipse has area pi*a*b. Only a source between
        // its two semiaxes needs the circle/ellipse intersection.
        const double ab = axes.prod() / scale;
        if (radius < axes.maxCoeff())
        {
            const double trace = axes.squaredNorm() - axes.cwiseProduct(sightline / scale).squaredNorm();
            const double a = std::sqrt(0.5 * (trace + std::sqrt(std::max(0.0, trace * trace - 4 * ab * ab))));
            const double b = ab / a;
            // Continue the inner contact scale for the off-axis blend.
            if (radius <= b)
                return scale / b;
            if (radius < a)
            {
                // Each quadrant consists of one circular and one elliptical sector.
                const double r2 = radius * radius;
                const double c = std::sqrt(r2 - b * b);
                const double s = std::sqrt(a * a - r2);
                const double overlap = r2 * std::atan2(b * s, a * c) + ab * std::atan2(c, s);
                return scale / std::sqrt(2 * overlap / std::numbers::pi);
            }
        }
        return scale / std::sqrt(ab);
    }

    static double projectedAngularScale(const Eigen::Vector3d& axes, const Eigen::Vector3d& offset,
                                        const Eigen::Vector3d& ray, double angularRadius)
    {
        const Eigen::Vector3d direction = ray.normalized();
        const double depth = offset.dot(direction);
        const Eigen::Vector3d normal = offset - direction * depth;
        const Eigen::Vector3d sightline = direction.cwiseProduct(axes);
        const double scale = sightline.norm();
        // In unit-sphere space the limb normal is undefined at the axis.
        // Preserve occulted area for central transits, then blend to the
        // directional extent as the stellar disc approaches the limb.
        const double sourceRadius = std::abs(depth) * angularRadius * scale;
        const double weight = std::clamp(normal.norm() - std::max(0.0, sourceRadius / axes.maxCoeff() - 1.0), 0.0, 1.0);
        const double limbScale = weight > 0.0 ? normal.normalized().cwiseQuotient(axes).norm() * scale : 0.0;
        if (weight == 1.0)
            return limbScale;
        return std::lerp(centralAngularScale(axes, sightline, scale, sourceRadius), limbScale, weight);
    }

    std::pair<double, double> projectLimb(const Eigen::Vector3d& axes, const Eigen::Quaterniond& rotation,
                                          const Eigen::Vector3d& displacement, const Eigen::Vector3d& unitDirection,
                                          double angularRadius = 0.0)
    {
        // In unit-sphere space the closest approach of the shadow ray is
        // the fractional distance to the projected ellipsoid limb.
        const Eigen::Matrix3d transform = (axes.maxCoeff() * axes.cwiseInverse()).asDiagonal() *
                                          rotation.toRotationMatrix();
        const Eigen::Vector3d ray = transform * unitDirection;
        const auto projection = setAxis(transform * displacement, ray.normalized());
        // The source disc becomes elliptical. Use its extent normal to the
        // projected limb, and transform each mesh fragment like the center.
        angularScale = static_cast<float>(projectedAngularScale(axes, (transform * displacement) / axes.maxCoeff(),
                                                              ray, angularRadius));
        worldToSphere = transform.cast<float>();
        return projection;
    }

    std::shared_ptr<const celestia::engine::EclipseProfile> profile;
    const Body* caster{ nullptr };
    Eigen::Quaternionf casterOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Vector3f origin{ Eigen::Vector3f::Zero() };
    Eigen::Vector3f direction{ Eigen::Vector3f::UnitZ() };
    float casterRadius{ 0.0f };
    float sourceRadius{ 0.0f };
    float sunAngularRadius{ 0.0f };
    bool angularVisibility{ false };
    float limbOffset{ 0.0f };
    float angularScale{ 1.0f };
    Eigen::Matrix3f worldToSphere{ Eigen::Matrix3f::Identity() };
};

struct RingShadow
{
    const RingSystem* ringSystem{ nullptr };
    Eigen::Quaternionf casterOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Vector3f origin{ Eigen::Vector3f::Zero() };
    Eigen::Vector3f direction{ Eigen::Vector3f::UnitZ() };
    float texLod{ 0.0f };
};

class LightingState
{
public:
    using EclipseShadowVector = std::vector<EclipseShadow>;

    LightingState()
    {
        shadows.fill(nullptr);
    };

    unsigned int nLights{ 0 };
    bool calibrated{ false };
    // Convert solar-at-1-AU irradiance to logical-pixel scene radiance.
    float radianceScale{ 1.0f };
    Eigen::Vector2f meshWeights{ Eigen::Vector2f::Ones() }; // display, exposure meter
    // Geometric albedo and opposition BRDF normalization, for the surface only.
    float surfaceReflectanceScale{ 1.0f };
    const Body* atmosphereParent{};
    const Body* secondaryIlluminator{};
    Eigen::Vector3d atmosphereOffset{ Eigen::Vector3d::Zero() };
    Eigen::Vector3f parentTransmission{ Eigen::Vector3f::Ones() };
    std::array<DirectionalLight, MaxLights> lights;
    std::array<EclipseShadowVector*, MaxLights> shadows;
    std::array<RingShadow, MaxLights> ringShadows;
    const RingSystem* shadowingRingSystem{ nullptr }; // nullptr when there are no ring shadows
    Eigen::Vector3f ringPlaneNormal{ Eigen::Vector3f::UnitZ() };
    Eigen::Vector3f ringCenter{ Eigen::Vector3f::Zero() };

    Eigen::Vector3f eyeDir_obj{ -Eigen::Vector3f::UnitZ() };
    Eigen::Vector3f eyePos_obj{ -Eigen::Vector3f::UnitZ() };

    Eigen::Vector3f ambientColor{ Eigen::Vector3f::Zero() };
};
