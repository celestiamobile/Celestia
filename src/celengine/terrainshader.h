// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>

namespace celestia::engine
{
// Supply the same object-space inputs as LODSphereMesh, leaving the planet
// material, scattering, shadows and projection on the normal shader path.
inline constexpr std::string_view TerrainAttributes = R"glsl(
layout(location = 0) in vec4 terrainPatch;
uniform highp sampler2D heightMap;
uniform highp sampler2D heightDetail;
uniform vec4 heightTile;
uniform float heightWindowFade;
uniform mat4 heightWeights;
uniform vec2 heightRange;
uniform vec3 terrainAxes;
uniform vec3 terrainEye;
const float terrainPi = 3.141592653589793;

float resident(ivec2 tile)
{
    if (heightTile.z == 2.0)
        tile.x = (tile.x + 4) & 3;
    if (any(lessThan(tile, ivec2(0))) || any(greaterThan(tile, ivec2(3))))
        return 0.0;
    return heightWeights[tile.x][tile.y];
}

float detailWeight(vec2 p)
{
    // Bilinear coverage cannot exceed 3/4 at a corner of a missing tile.
    // Start blending above that threshold so an absent page is never sampled.
    ivec2 i = ivec2(floor(p - 0.5));
    // Keep the interior of even an isolated tile at its measured height.
    // Interpolate residency only within 1/8 tile of the boundary.
    vec2 f = clamp(4.0 * fract(p - 0.5) - 1.5, 0.0, 1.0);
    float top = mix(resident(i), resident(i + ivec2(1, 0)), f.x);
    float bottom = mix(resident(i + ivec2(0, 1)), resident(i + ivec2(1, 1)), f.x);
    // Leave room for the half-texel filter footprint on both axes.
    return smoothstep(0.75 + 2.0 / heightTile.w, 1.0, mix(top, bottom, f.y));
}

float elevation(vec2 uv, vec2 texel)
{
    vec2 baseUV = vec2(uv.x, clamp(uv.y, texel.y * 0.5, 1.0 - texel.y * 0.5));
    float value = textureLod(heightMap, baseUV, 0.0).r;
    if (heightTile.z > 0.0)
    {
        vec2 coord = uv * vec2(2.0, 1.0) * heightTile.z;
        vec2 p = coord - floor(heightTile.xy);
        p.x = mod(p.x, 2.0 * heightTile.z);
        // Only rolling windows need an observer-centered fade. A fixed
        // survey already fades at missing pages through detailWeight.
        vec2 offset = abs(p - fract(heightTile.xy) - 1.5);
        float edge = heightTile.z == 2.0 ? offset.y : max(offset.x, offset.y);
        // Longitudinal detail collapses to a point at the poles. Fade before
        // one entire tile projects to less than a grid cell in latitude.
        float width = sin(terrainPi * clamp(uv.y, 0.0, 1.0)) * heightTile.w;
        float weight = detailWeight(p) * smoothstep(1.0, 16.0, width);
        weight *= 1.0 - heightWindowFade * smoothstep(0.65, 1.0, edge);
        if (weight > 0.0)
            value = mix(value, textureLod(heightDetail, coord * 0.25, 0.0).r, weight);
    }
    return heightRange.x + heightRange.y * value;
}

vec2 terrainUV()
{
    ivec2 grid = ivec2(gl_VertexID % 17, gl_VertexID / 17);
    int mask = int(terrainPatch.w);
    if ((grid.x == 0 && (mask & 1) != 0) || (grid.x == 16 && (mask & 2) != 0))
        grid.y -= grid.y & 1;
    if ((grid.y == 0 && (mask & 4) != 0) || (grid.y == 16 && (mask & 8) != 0))
        grid.x -= grid.x & 1;
    return terrainPatch.xy + vec2(grid) * terrainPatch.z * vec2(0.5, 1.0);
}
)glsl";

// Subtract the eye before projection. Combining planet-scale translation
// with projection loses the small depth differences at overlapping cliffs.
inline constexpr std::string_view TerrainProjection = R"glsl(
    set_vp(vec4(in_Position.xyz - terrainEye, 1.0));
)glsl";

inline constexpr std::string_view TerrainVertex = R"glsl(
    vec2 uv = terrainUV();
    vec4 in_TexCoord0 = vec4(uv, 0.0, 1.0);
    float lon = (2.0 * terrainPi) * fract(uv.x);
    float lat = terrainPi * (0.5 - uv.y);
    float c = (uv.y == 0.0 || uv.y == 1.0) ? 0.0 : cos(lat);
    vec3 in_Normal = vec3(c * cos(lon), sin(lat), -c * sin(lon));
    vec3 in_Tangent = vec3(-sin(lon), 0.0, -cos(lon));
    vec2 texel = 1.0 / vec2(textureSize(heightMap, 0));
    float h = elevation(uv, texel);
    float radius = 1.0 + h / length(terrainAxes * in_Normal);
    vec4 in_Position = vec4(in_Normal * radius, 1.0);
)glsl";

inline constexpr std::string_view TerrainShadowWidth = "const float terrainPenumbra = 0.006;\n";

// Trace the primary light on the local tangent plane. Use the same filtered
// height field as the geometry, with close samples and a bounded distant tail.
inline constexpr std::string_view TerrainShadow = R"glsl(
out float terrainClearance;
float filteredGap(float gap, float d, float width)
{
    // Keep the angular penumbra intact. Outside it, attenuate near-field
    // slopes so one height texel cannot dominate a stretched cliff triangle.
    return mix(clamp(gap, -terrainPenumbra, terrainPenumbra), gap, d / (d + width));
}

float terrainLight(vec2 uv, vec2 texel, vec3 up, vec3 east, float c, float h, vec3 light)
{
    // Clipping too close to zero pins steep shadow edges to triangle midpoints.
    const float maxClearance = 2.0;
    const float filterTexels = 8.0;
    // An untraced vertex has no measured clearance. Keep its old lit
    // fallback on the same scale as a neighboring one-texel sample.
    float untraced = filteredGap(0.4, 1.0, filterTexels);
    float vertical = dot(up, light);
    if (vertical <= 0.0 || vertical > 0.9999 || c < 0.01)
        return untraced;
    vec2 dir = vec2(dot(east, light), -dot(cross(up, east), light));
    float horizontal = length(dir);
    float slope = vertical / horizontal;
    vec2 rate = dir / (horizontal * terrainPi * vec2(2.0 * c, 1.0));
    float spacing = terrainPi * (heightTile.z > 0.0 ? 1.0 / (heightTile.z * heightTile.w) : texel.y);
    float clearance = maxClearance;
    float bias = heightRange.y / 510.0;
    float d = spacing;
    float best = 0.0;
    float bestGap = 0.0;
    float filterWidth = filterTexels * spacing;
    // Keep the first sample as the light rises above the highest terrain.
    float limit = min(0.04, max(spacing, (heightRange.x + heightRange.y - h) / slope));
    for (int i = 0; i < 24; ++i)
    {
        vec2 sampleUV = uv + d * rate;
        if (d > limit || sampleUV.y <= 0.0 || sampleUV.y >= 1.0)
            break;
        float gap = slope + 0.5 * d + (h + bias - elevation(sampleUV, texel)) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
        if (clearance <= -maxClearance)
            return -maxClearance;
        // Refine the actual horizon, independent of the interpolation filter.
        if (i == 0 || gap < bestGap)
        {
            bestGap = gap;
            best = d;
        }
        d = d * 1.16 + spacing;
    }
    if (best == 0.0)
        return untraced;

    // The coarse march can straddle a narrow crest. Search between its
    // neighbors before interpolating the signed horizon gap across the mesh.
    float stepSize = (best * 0.16 + spacing) * 0.25;
    for (int i = -3; i <= 3; ++i)
    {
        d = best + float(i) * stepSize;
        vec2 sampleUV = uv + d * rate;
        if (i == 0 || d < spacing || d > limit || sampleUV.y <= 0.0 || sampleUV.y >= 1.0)
            continue;
        float gap = slope + 0.5 * d + (h + bias - elevation(sampleUV, texel)) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
    }
    return max(clearance, -maxClearance);
}
)glsl";

// An authored normal map already represents relief in the ellipsoid frame.
// Only derive slopes from elevation if no such map is present.
inline constexpr std::string_view TerrainNormal = R"glsl(
    if (c > 0.00001)
    {
        vec2 delta = heightTile.z > 0.0 ? vec2(0.5, 1.0) / (heightTile.z * heightTile.w) : texel;
        // Aim for four height increments between samples to limit
        // quantization noise. Cap the longitude step near the poles.
        float spacing = 2.0 * heightRange.y / (255.0 * terrainPi * radius);
        delta = max(delta, min(vec2(0.25), spacing * vec2(0.5 / c, 1.0)));
        float du = elevation(uv + vec2(delta.x, 0.0), texel) - elevation(uv - vec2(delta.x, 0.0), texel);
        float dv = elevation(uv + vec2(0.0, delta.y), texel) - elevation(uv - vec2(0.0, delta.y), texel);
        vec3 north = cross(in_Normal, in_Tangent);
        in_Normal = normalize(in_Normal - in_Tangent * (du / (4.0 * terrainPi * radius * c * delta.x))
                              + north * (dv / (2.0 * terrainPi * radius * delta.y)));
    }
)glsl";
}
