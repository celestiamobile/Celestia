// Copyright (C) 2006, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "lightenv.h"

#include <algorithm>
#include <cmath>

#include <celastro/astro.h>
#include "body.h"
#include "star.h"
#include "starcolors.h"
#include "univcoord.h"

namespace celestia::engine
{

namespace
{

Color legacyTintColor(float temp)
{
    if (temp > 30000.0f)
        return Color(0.8f, 0.8f, 1.0f);
    if (temp > 10000.0f)
        return Color(0.9f, 0.9f, 1.0f);
    if (temp > 5400.0f)
        return Color(1.0f, 1.0f, 1.0f);
    if (temp > 3900.0f)
        return Color(1.0f, 0.9f, 0.8f);
    if (temp > 2000.0f)
        return Color(1.0f, 0.7f, 0.7f);
    return Color(1.0f, 0.4f, 0.4f);
}

float estimateReflectedLightFraction(const Eigen::Vector3d& toSun,
                                     const Eigen::Vector3d& toObject, float radius)
{
    // Approximate a Lambertian reflector using its sub-point and two horizon points.
    double distance = toObject.norm();
    float cosTheta = std::min(static_cast<float>(radius / distance), 0.999f);
    float cosPhi = std::clamp(static_cast<float>(toSun.dot(toObject) / (distance * toSun.norm())), -1.0f, 1.0f);
    float s = std::sqrt((1.0f - cosPhi * cosPhi) * (1.0f - cosTheta * cosTheta));
    float cosPhi1 = cosPhi * cosTheta - s;
    float cosPhi2 = cosPhi * cosTheta + s;
    return (2.0f * std::max(cosPhi, 0.0f) + std::max(cosPhi1, 0.0f) +
            std::max(cosPhi2, 0.0f)) * 0.25f;
}

} // namespace

void
setupLightSources(std::span<const Star* const> stars, const UniversalCoord& origin, double time,
                   std::vector<LightSource>& result, float saturation,
                   const ColorTemperatureTable& colors, bool linear)
{
    constexpr float DarkPoint = 780.0f;
    constexpr float FadePoint = 1000.0f;
    result.clear();
    for (const auto* star : stars)
    {
        float temperature = star->getTemperature();
        if (!star->getVisibility() || temperature <= DarkPoint)
            continue;
        LightSource light;
        light.position = star->getPosition(time).offsetFromKm(origin);
        light.luminosity = star->getLuminosity();
        light.radius = star->getRadius();
        if (colors.type() == ColorTableType::Enhanced)
            light.color = legacyTintColor(temperature).linearize(linear);
        else
        {
            float fade = temperature < FadePoint
                ? (temperature - DarkPoint) / (FadePoint - DarkPoint) : 1.0f;
            light.luminosity *= fade;
            light.color = colors.lookupTintColor(temperature, saturation, fade);
        }
        result.push_back(light);
    }
}

void
setupSecondaryLightSources(std::span<SecondaryIlluminator> secondary,
                            std::span<const LightSource> primary)
{
    constexpr float au = astro::kilometersToAU(1.0f);
    for (auto& reflector : secondary)
    {
        reflector.reflectedIrradiance = 0;
        for (const auto& source : primary)
            reflector.reflectedIrradiance += source.luminosity /
                (static_cast<float>((reflector.position_v - source.position).squaredNorm()) * au * au);
        reflector.reflectedIrradiance *= reflector.body->getGeomAlbedo();
    }
}

void
setupObjectLighting(std::span<const LightSource> suns, std::span<const SecondaryIlluminator> secondary,
                     const Eigen::Quaternionf& orientation, const Eigen::Vector3f& scale,
                     const Eigen::Vector3f& position, bool normalized, LightingState& result, bool linear)
{
    result.nLights = 0;
    unsigned int count = std::min(MaxLights, static_cast<unsigned int>(suns.size()));
    if (count == 0)
        return;
    unsigned int i;
    for (i = 0; i < count; ++i)
    {
        Eigen::Vector3d direction = suns[i].position - position.cast<double>();
        auto& light = result.lights[i];
        light.direction_eye = direction.cast<float>();
        light.direction_eye.normalize();
        float distance = astro::kilometersToAU(static_cast<float>(direction.norm()));
        light.irradiance = suns[i].luminosity / (distance * distance);
        light.color = suns[i].color;
        light.position = direction;
        light.apparentSize = static_cast<float>(suns[i].radius / direction.norm());
        light.castsShadows = true;
    }
    if (!secondary.empty() && i < MaxLights - 1)
    {
        float maximum = 0;
        const SecondaryIlluminator* brightest = nullptr;
        Eigen::Vector3d object = position.cast<double>();
        for (const auto& reflector : secondary)
        {
            Eigen::Vector3d toReflector = reflector.position_v - object;
            float distanceSquared = static_cast<float>(toReflector.squaredNorm()) /
                (reflector.radius * reflector.radius);
            if (distanceSquared <= 0.01f)
                continue;
            float irradiance = reflector.reflectedIrradiance / distanceSquared;
            if (irradiance > maximum)
            {
                irradiance *= estimateReflectedLightFraction(object - suns[0].position,
                                                              toReflector, reflector.radius);
                if (irradiance > maximum)
                {
                    maximum = irradiance;
                    brightest = &reflector;
                }
            }
        }
        if (brightest != nullptr)
        {
            auto& light = result.lights[i];
            light.direction_eye = (brightest->position_v - object).cast<float>().normalized();
            light.irradiance = maximum;
            light.color = brightest->body->getSurface().color.linearize(linear);
            light.position.setZero();
            light.apparentSize = 0;
            light.castsShadows = false;
            ++count;
        }
    }
    if (count == 2)
    {
        if (result.lights[0].irradiance < result.lights[1].irradiance)
            std::swap(result.lights[0], result.lights[1]);
    }
    else if (count > 2)
        std::sort(result.lights.begin(), result.lights.begin() + count,
                  [](const auto& a, const auto& b) { return a.irradiance > b.irradiance; });
    float total = 0;
    for (i = 0; i < count; ++i)
        total += result.lights[i].irradiance;
    if (total == 0)
        return;
    Eigen::Matrix3f rotation = orientation.toRotationMatrix();
    // Legacy displays lift dim secondary light; linear rendering only normalizes total irradiance.
    constexpr float MinimumVisible = 1.0f / 10000.0f;
    const float gamma = std::log(1.0f / 255.0f) / std::log(MinimumVisible);
    for (i = 0; i < count && (linear || result.lights[i].irradiance > MinimumVisible * total); ++i)
    {
        auto& light = result.lights[i];
        light.irradiance = linear ? light.irradiance / total : std::pow(light.irradiance / total, gamma);
        light.direction_obj = rotation * light.direction_eye;
        ++result.nLights;
    }
    result.eyePos_obj = scale.cwiseInverse().asDiagonal() * rotation * -position;
    result.eyeDir_obj = position.isZero() ? -Eigen::Vector3f::UnitZ()
                                         : Eigen::Vector3f((rotation * -position).normalized());
    float distance = result.eyePos_obj.norm();
    if (distance > 100.0f && normalized)
        result.eyePos_obj *= 100.0f / distance;
    result.ambientColor.setZero();
}

} // namespace celestia::engine
