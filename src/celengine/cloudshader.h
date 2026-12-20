// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>

namespace celestia::engine
{

inline constexpr std::string_view CloudOpticalDepth = R"glsl(
// x: depth scale; yzw: eye scale, height/radius and night radiance.
// Surface pass: y = shadow strength, z = planet radius / shell radius.
uniform vec4 cloudOptics;

// Treat the authored alpha as nadir opacity. Cap the slant path at the limb.
float cloudTransmission(float alpha, float mu)
{
    return pow(clamp(1.0 - alpha, 0.0, 1.0), min(cloudOptics.x, 1e6) / max(abs(mu), 0.05));
}
)glsl";

inline constexpr std::string_view CloudShadow = R"glsl(
float cloudShadow(float alpha, vec3 surface, vec3 sun)
{
    // The ray's impact parameter is the same at the surface and the shell.
    vec3 origin = surface * cloudOptics.z;
    vec3 offset = cross(origin, sun);
    float impact2 = dot(offset, offset);
    if (impact2 > 1.0 || (dot(origin, origin) > 1.0 && dot(origin, sun) >= 0.0))
        return 1.0;
    float mu = sqrt(1.0 - impact2);
    return mix(1.0, cloudTransmission(alpha, mu), cloudOptics.y);
}
)glsl";

inline constexpr std::string_view CloudOpacity = R"glsl(
vec3 cloudView = eyePosition * cloudOptics.y - N;
float cloudMu = dot(N, cloudView) * inversesqrt(max(dot(cloudView, cloudView), 1e-12));
fragColor.a = diff.a * (1.0 - cloudTransmission(color.a, cloudMu));
)glsl";

inline constexpr std::string_view CloudNightGlow = R"glsl(
// Approximate the illuminated footprint by a diameter of two cloud heights.
// The ground UV is independent of cloud drift. Never sharpen the screen footprint.
vec2 nightSize = vec2(textureSize(nightTex, 0));
vec2 pixel = nightTexCoord * nightSize;
float footprint = max(length(dFdx(pixel)), length(dFdy(pixel)));
float diameter = cloudOptics.z * nightSize.y * (2.0 / 3.14159265);
float lod = log2(max(1.0, max(footprint, diameter)));
vec3 city = textureLod(nightTex, nightTexCoord, lod).rgb;
// Alpha blending supplies the intercepted fraction. Thick clouds transmit less glow.
float verticalTransmission = cloudTransmission(color.a, 1.0);
fragColor.rgb += city * (0.5 * verticalTransmission * totalLight * cloudOptics.w);
)glsl";

} // namespace celestia::engine
