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

inline constexpr std::string_view CloudVolumeFunctions = R"glsl(
uniform float cloudThickness;
uniform float texCoordOffset;

// Interpolate a lattice in planet space so detail is continuous at the map seam.
vec4 cloudHash(vec4 seed)
{
    uvec4 bits = uvec4(ivec4(seed));
    bits ^= bits >> 16u;
    bits *= 0x7feb352du;
    bits ^= bits >> 15u;
    bits *= 0x846ca68bu;
    bits ^= bits >> 16u;
    return vec4(bits) * (1.0 / 4294967296.0);
}

float cloudNoise(vec3 p)
{
    vec3 cell = floor(p);
    vec3 f = smoothstep(vec3(0.0), vec3(1.0), fract(p));
    vec4 corners = dot(cell, vec3(1.0, 157.0, 8311.0)) + vec4(0.0, 1.0, 157.0, 158.0);
    vec4 plane = mix(cloudHash(corners), cloudHash(corners + 8311.0), f.z);
    return mix(mix(plane.x, plane.y, f.x), mix(plane.z, plane.w, f.x), f.y);
}
)glsl";

inline constexpr std::string_view CloudVolume = R"glsl(
float cloudUpLight = 0.0;
{
    vec3 eye = eyePosition * cloudOptics.y;
    bool belowTop = dot(eye, eye) < 1.0;
    vec3 ray = normalize(belowTop ? eye - N : N - eye);
    float mu = max(-dot(N, ray), 0.0);
    float depth = max(cloudThickness, 1e-6);
    // Stable near root at the cloud base, or the whole chord for a grazing ray.
    float gap = depth * (2.0 - depth);
    float lengthInCloud = mu * mu < gap ? 2.0 * mu : gap / (mu + sqrt(max(0.0, mu * mu - gap)));
    if (belowTop)
        lengthInCloud = min(lengthInCloud, length(eye - N));
    float span = lengthInCloud / depth;
    // Grow the last interval gradually instead of shifting every sample at once.
    float steps = clamp(5.0 + span, 6.0, 16.0);
    float stride = lengthInCloud / steps;
    vec2 dx = dFdx(diffTexCoord);
    vec2 dy = dFdy(diffTexCoord);
    vec2 mapSize = vec2(textureSize(diffTex, 0));
    float footprintTexels = max(length(dx * mapSize), length(dy * mapSize));
    float magnification = 1.0 - smoothstep(0.125, 1.0, footprintTexels);
    float latitudeRadius = max(length(N.xz), 0.001);
    vec3 east = vec3(N.z, 0.0, -N.x) / latitudeRadius;
    vec3 south = cross(east, N);
    vec2 uvRate = vec2(dot(ray, east) * 0.5 / latitudeRadius, dot(ray, south)) / 3.14159265;
    float angle = 6.28318531 * texCoordOffset;
    mat2 drift = mat2(cos(angle), -sin(angle), sin(angle), cos(angle));
    // Grazing rays can skip entire noise cells even when pixels are small.
    float sampleSpan = max(stride, max(length(dFdx(N)), length(dFdy(N)))) / depth;
    float detail = 1.0 - smoothstep(0.4, 1.5, sampleSpan);
    float erosion = 1.0 - smoothstep(0.2, 0.4, sampleSpan);
    float sunMu = max(dot(N, light_direction[0]), 0.0);
    vec3 sun = light_direction[0];
    sun.xz = drift * sun.xz;
    float transmittance = 1.0;
    float lighting = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        if (float(i) >= steps)
            break;
        float ds = stride * min(1.0, steps - float(i));
        float t = float(i) * stride + 0.5 * ds;
        // Coordinates start at the top, but absorption accumulates nearest first.
        if (belowTop)
            t = lengthInCloud - t;
        float h = clamp(t * (2.0 * mu - t) / gap, 0.0, 1.0);
        vec2 uv = diffTexCoord + t * uvRate;
        // Ease across texel centers to avoid bilinear slope breaks seen from below.
        if (magnification > 0.0)
        {
            vec2 f = fract(uv * mapSize - 0.5);
            uv += magnification * (smoothstep(vec2(0.0), vec2(1.0), f) - f) / mapSize;
        }
        uv.y = clamp(uv.y, 0.5 / mapSize.y, 1.0 - 0.5 / mapSize.y);
        float coverage = textureGrad(diffTex, uv, dx, dy).a;
        if (coverage <= 0.0)
            continue;
        float density = 6.0 * h * (1.0 - h);
        float sunDensity = 1.0;
        if (detail > 0.0)
        {
            vec3 p = N + t * ray;
            p.xz = drift * p.xz;
            p /= 1.6 * depth;
            float noise = cloudNoise(p);
            if (erosion > 0.0)
                noise += 0.45 * erosion * (cloudNoise(p * 4.0) - 0.5);
            density *= max(0.0, 1.0 + detail * 2.6 * (noise - 0.5));
            if (sunMu > 0.0)
            {
                vec3 towardSun = sun * (0.32 * h / max(sunMu, 0.15));
                sunDensity = max(0.0, 1.0 + detail * 2.6 * (cloudNoise(p + towardSun) - 0.5));
            }
        }
        float tau = -log(max(1.0 - coverage, 1e-5)) * cloudOptics.x;
        float absorbed = transmittance * (1.0 - exp(-tau * density * ds / depth));
        // Estimate the sunward column instead of marching a secondary ray per sample.
        float above = h * h * (3.0 - 2.0 * h);
        float direct = exp(-tau * above * sunDensity / max(sunMu, 0.1));
        lighting += absorbed * (0.48 + 0.72 * direct);
        cloudUpLight += absorbed * exp(-tau * (1.0 - above));
        transmittance -= absorbed;
        // Even a small residual can saturate the HDR solar disc behind a cloud.
        if (transmittance < 1e-6)
        {
            transmittance = 0.0;
            break;
        }
    }
    float cloudAlpha = 1.0 - transmittance;
    fragColor.rgb *= lighting / max(cloudAlpha, 1e-5);
    cloudUpLight /= max(cloudAlpha, 1e-5);
    fragColor.a = diff.a * cloudAlpha;
}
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
fragColor.rgb += city * (0.5 * cloudUpLight * totalLight * cloudOptics.w);
)glsl";

} // namespace celestia::engine
