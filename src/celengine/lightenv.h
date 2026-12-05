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
#include <span>
#include <vector>

#include <celutil/color.h>
#include <Eigen/Core>
#include <Eigen/Geometry>

constexpr inline unsigned int MaxLights = 8;

class Body;
class Star;
class UniversalCoord;
class ColorTemperatureTable;
struct RingSystem;

struct LightSource
{
    Eigen::Vector3d position;
    Color color;
    float luminosity;
    float radius;
};

struct SecondaryIlluminator
{
    const Body* body;
    Eigen::Vector3d position_v;
    float radius;
    float reflectedIrradiance;
};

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
    const Body* caster{ nullptr };
    Eigen::Quaternionf casterOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Vector3f origin{ Eigen::Vector3f::Zero() };
    Eigen::Vector3f direction{ Eigen::Vector3f::UnitZ() };
    float penumbraRadius{ 0.0f };
    float umbraRadius{ 0.0f };
    float maxDepth{ 0.0f };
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

namespace celestia::engine
{

inline constexpr float PlanetshineDistanceLimitFactor = 100.0f;
inline constexpr float PlanetshinePixelSizeLimit = 0.1f;

inline bool lightInfluenceIntersectsView(double depth, double perpendicularDistanceSquared,
                                         float influenceRadius, double sinViewAngle, double invCosViewAngle)
{
    if (depth <= -influenceRadius)
        return false;
    double maxPerpDist = (influenceRadius + depth * sinViewAngle) * invCosViewAngle;
    return perpendicularDistanceSquared < maxPerpDist * maxPerpDist;
}

void setupLightSources(std::span<const Star* const>, const UniversalCoord&, double,
                       std::vector<LightSource>&, float tintSaturation,
                       const ColorTemperatureTable&, bool linear);
void setupSecondaryLightSources(std::span<SecondaryIlluminator>, std::span<const LightSource>);
void setupObjectLighting(std::span<const LightSource>, std::span<const SecondaryIlluminator>,
                         const Eigen::Quaternionf&, const Eigen::Vector3f& scale,
                         const Eigen::Vector3f& position, bool normalized, LightingState&, bool linear);

} // namespace celestia::engine
