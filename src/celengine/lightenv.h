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

#include <array>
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
};

struct EclipseShadow
{
    void setRadii(double radius, double axialDistance, double angularRadius)
    {
        casterRadius = static_cast<float>(radius);
        sourceRadius = static_cast<float>(axialDistance * angularRadius);
        sunAngularRadius = static_cast<float>(angularRadius);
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

    std::shared_ptr<const celestia::engine::EclipseProfile> profile;
    const Body* caster{ nullptr };
    Eigen::Quaternionf casterOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Vector3f origin{ Eigen::Vector3f::Zero() };
    Eigen::Vector3f direction{ Eigen::Vector3f::UnitZ() };
    float casterRadius{ 0.0f };
    float sourceRadius{ 0.0f };
    float sunAngularRadius{ 0.0f };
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
