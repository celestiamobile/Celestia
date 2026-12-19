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
uniform highp int heightPages;
uniform vec2 heightRange;
uniform vec3 terrainAxes;
uniform vec3 terrainEye;
const float terrainPi = 3.141592653589793;

float detailWeight(vec2 p)
{
    // Bilinear coverage cannot exceed 3/4 at a corner of a missing tile.
    // Start blending above that threshold so an absent page is never sampled.
    ivec2 i = ivec2(floor(p - 0.5));
    if (any(lessThan(i, ivec2(-1))) || any(greaterThan(i, ivec2(3))))
        return 0.0;
    int pages = heightPages >> ((i.y + 1) * 6 + i.x + 1);
    // Keep the interior of even an isolated tile at its measured height.
    // Interpolate residency only within 1/8 tile of the boundary.
    vec2 f = clamp(4.0 * fract(p - 0.5) - 1.5, 0.0, 1.0);
    float top = mix(float(pages & 1), float((pages >> 1) & 1), f.x);
    float bottom = mix(float((pages >> 6) & 1), float((pages >> 7) & 1), f.x);
    // Leave room for the half-texel filter footprint on both axes.
    return smoothstep(0.75 + 2.0 / heightTile.w, 1.0, mix(top, bottom, f.y));
}

// Filtering R8 directly can round the interpolated height to a whole
// elevation step. A moving shadow ray needs the fractional height.
float filteredHeight(highp sampler2D heights, vec2 cell, bool atlas)
{
    vec2 f = fract(cell);
    ivec2 size = textureSize(heights, 0);
#if __VERSION__ >= 400 || (defined(GL_ES) && __VERSION__ >= 310)
    // Gather at the cell center so rounding cannot select a different footprint.
    vec4 taps = textureGather(heights, (floor(cell) + 1.0) / vec2(size));
    return mix(mix(taps.w, taps.z, f.x), mix(taps.x, taps.y, f.x), f.y);
#else
    ivec2 i = ivec2(floor(cell));
    // Only the repeating detail atlas is guaranteed to be power-of-two.
    ivec2 j;
    if (atlas)
    {
        i &= size - 1;
        j = (i + 1) & (size - 1);
    }
    else
    {
        if (i.x < 0)
            i.x += size.x;
        j = ivec2(i.x + 1 == size.x ? 0 : i.x + 1, min(i.y + 1, size.y - 1));
    }
    float a = texelFetch(heights, i, 0).r;
    float b = texelFetch(heights, ivec2(j.x, i.y), 0).r;
    float c = texelFetch(heights, ivec2(i.x, j.y), 0).r;
    float d = texelFetch(heights, j, 0).r;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
#endif
}

float shadowHeight(vec2 tile)
{
    return filteredHeight(heightDetail, tile * heightTile.w - 0.5, true);
}

float baseHeight(vec2 uv, vec2 texel, bool shadowRay)
{
    if (shadowRay)
    {
        vec2 size = vec2(textureSize(heightMap, 0));
        vec2 cell = vec2(fract(uv.x), uv.y) * size - 0.5;
        cell.y = clamp(cell.y, 0.0, size.y - 1.0);
        return filteredHeight(heightMap, cell, false);
    }
    vec2 baseUV = vec2(uv.x, clamp(uv.y, texel.y * 0.5, 1.0 - texel.y * 0.5));
    return textureLod(heightMap, baseUV, 0.0).r;
}

float elevation(vec2 uv, vec2 texel, vec2 offsetUV, bool shadowRay)
{
    if (heightTile.z > 0.0)
    {
        vec2 scale = vec2(2.0, 1.0) * heightTile.z;
        vec2 coord = uv * scale;
        vec2 delta = offsetUV * scale;
        vec2 p = (coord - floor(heightTile.xy)) + delta;
        p.x = mod(p.x, 2.0 * heightTile.z);
        // Only rolling windows need an observer-centered fade. A fixed
        // survey already fades at missing pages through detailWeight.
        vec2 offset = abs(p - fract(heightTile.xy) - 1.5);
        float edge = heightTile.z == 2.0 ? offset.y : max(offset.x, offset.y);
        // Longitudinal detail collapses to a point at the poles. Fade before
        // one entire tile projects to less than a grid cell in latitude.
        float width = sin(terrainPi * clamp(uv.y + offsetUV.y, 0.0, 1.0)) * heightTile.w;
        float weight = detailWeight(p) * smoothstep(1.0, 16.0, width);
        weight *= 1.0 - heightWindowFade * smoothstep(0.65, 1.0, edge);
        if (weight > 0.0)
        {
            // Add the ray offset within the repeating atlas, not at planet scale.
            float value = shadowRay ? shadowHeight(mod(coord, 4.0) + delta)
                                    : textureLod(heightDetail, coord * 0.25, 0.0).r;
            if (weight < 1.0)
                value = mix(baseHeight(uv + offsetUV, texel, shadowRay), value, weight);
            return heightRange.x + heightRange.y * value;
        }
    }
    return heightRange.x + heightRange.y * baseHeight(uv + offsetUV, texel, shadowRay);
}

float elevation(vec2 uv, vec2 texel)
{
    return elevation(uv, texel, vec2(0.0), false);
}

ivec2 terrainGrid()
{
    ivec2 grid = ivec2(gl_VertexID % 17, gl_VertexID / 17);
    int mask = int(terrainPatch.w);
    if ((grid.x == 0 && (mask & 1) != 0) || (grid.x == 16 && (mask & 2) != 0))
        grid.y -= grid.y & 1;
    if ((grid.y == 0 && (mask & 4) != 0) || (grid.y == 16 && (mask & 8) != 0))
        grid.x -= grid.x & 1;
    return grid;
}
)glsl";

// Subtract the eye before projection. Combining planet-scale translation
// with projection loses the small depth differences at overlapping cliffs.
inline constexpr std::string_view TerrainProjection = R"glsl(
    set_vp(vec4(terrainOffset, 1.0));
)glsl";

inline constexpr std::string_view TerrainSample = R"glsl(
struct TerrainPoint
{
    vec3 position;
    vec3 normal;
    vec3 tangent;
    float clearance;
    float parentClearance;
    float weight;
};

TerrainPoint terrainPoint(vec2 uv)
{
    float lon = (2.0 * terrainPi) * fract(uv.x);
    float lat = terrainPi * (0.5 - uv.y);
    float c = (uv.y == 0.0 || uv.y == 1.0) ? 0.0 : cos(lat);
    vec3 in_Normal = vec3(c * cos(lon), sin(lat), -c * sin(lon));
    vec3 in_Tangent = vec3(-sin(lon), 0.0, -cos(lon));
    vec2 texel = 1.0 / vec2(textureSize(heightMap, 0));
    float h = elevation(uv, texel);
    float radius = 1.0 + h / length(terrainAxes * in_Normal);
    vec3 pointPosition = in_Normal * radius;
    float clearance = 0.0;
)glsl";

inline constexpr std::string_view TerrainVertex = R"glsl(
    return TerrainPoint(pointPosition, in_Normal, in_Tangent, clearance, clearance, 0.0);
}

TerrainPoint terrainVertex(ivec2 grid, vec2 uv, vec2 stepUV, out vec3 offset)
{
    TerrainPoint point = terrainPoint(uv);
    offset = point.position - terrainEye;
    int weights = int(terrainPatch.w) >> 4;
    if (weights != 0)
    {
        int shift = grid.x == 0 ? 3 : grid.x == 16 ? 6 : grid.y == 0 ? 9 : grid.y == 16 ? 12 : 0;
        float weight = float((weights >> shift) & 7) * 0.125;
        // Odd grid points bisect a parent edge or its bottom-left to
        // top-right diagonal. Interpolate in eye-relative coordinates.
        ivec2 delta = (grid & 1) * ivec2(1, -1);
        // A settled vertex can share a triangle with a younger edge.
        // Keep both horizons on that one-cell border until the edge settles.
        bool moving = weight > 0.0;
#ifdef TERRAIN_SHADOWS
        moving = (weights & 7) != 0 ||
                 (grid.x <= 1 && (weights & (7 << 3)) != 0) ||
                 (grid.x >= 15 && (weights & (7 << 6)) != 0) ||
                 (grid.y <= 1 && (weights & (7 << 9)) != 0) ||
                 (grid.y >= 15 && (weights & (7 << 12)) != 0);
#endif
        if (moving && any(notEqual(delta, ivec2(0))))
        {
            vec2 d = vec2(delta) * stepUV;
            TerrainPoint a = terrainPoint(uv - d);
            TerrainPoint b = terrainPoint(uv + d);
            vec3 midpoint = ((a.position - terrainEye) + (b.position - terrainEye)) * 0.5;
            if (weight > 0.0)
            {
                offset = mix(offset, midpoint, weight);
                point.position = offset + terrainEye;
                point.normal = mix(point.normal, (a.normal + b.normal) * 0.5, weight);
            }
            point.parentClearance = (a.clearance + b.clearance) * 0.5;
            point.weight = weight;
        }
    }
    return point;
}
)glsl";

inline constexpr std::string_view TerrainInputs = R"glsl(
    ivec2 grid = terrainGrid();
    vec2 stepUV = terrainPatch.z * vec2(0.5, 1.0);
    vec2 uv = terrainPatch.xy + vec2(grid) * stepUV;
    vec3 terrainOffset;
    TerrainPoint vertex = terrainVertex(grid, uv, stepUV, terrainOffset);
    vec4 in_TexCoord0 = vec4(uv, 0.0, 1.0);
    vec4 in_Position = vec4(vertex.position, 1.0);
    vec3 in_Normal = vertex.normal;
    vec3 in_Tangent = vertex.tangent;
)glsl";

inline constexpr std::string_view TerrainShadowWidth = "const float terrainPenumbra = 0.006;\n";

// Trace the primary light on the local tangent plane. Use the same filtered
// height field as the geometry, with close samples and a bounded distant tail.
inline constexpr std::string_view TerrainShadow = R"glsl(
#define TERRAIN_SHADOWS
out vec4 terrainClearance;
float filteredGap(float gap, float d, float width)
{
    // Keep the angular penumbra intact. Outside it, attenuate near-field
    // slopes so one height texel cannot dominate a stretched cliff triangle.
    return mix(clamp(gap, -terrainPenumbra, terrainPenumbra), gap, d / (d + width));
}

// A ray inside four resident pages needs no per-sample coverage checks.
bool insideDetail(vec2 uv, vec2 delta)
{
    if (heightTile.z == 0.0 || heightWindowFade != 0.0)
        return false;
    vec2 scale = vec2(2.0, 1.0) * heightTile.z;
    vec2 p = uv * scale - floor(heightTile.xy);
    p.x = mod(p.x, scale.x);
    vec2 q = p + delta * scale;
    ivec2 i = ivec2(clamp(floor((p + q) * 0.5 - 0.5), 0.0, 2.0));
    int pages = heightPages >> ((i.y + 1) * 6 + i.x + 1);
    vec2 edge = max(abs(p - vec2(i) - 1.0), abs(q - vec2(i) - 1.0));
    float pole = min(uv.y, 1.0 - uv.y) - abs(delta.y);
    // Leave the 1/8-page blend margin and the polar fade to elevation().
    return (pages & 0xc3) == 0xc3 && max(edge.x, edge.y) < 0.875 && pole * heightTile.w > 8.0;
}

float traceHorizon(vec2 uv, vec2 texel, vec2 rate, float slope, float h,
                   float spacing, float limit, bool local)
{
    // Clipping too close to zero pins steep shadow edges to triangle midpoints.
    const float maxClearance = 2.0;
    const float filterTexels = 8.0;
    // An untraced vertex has no measured clearance. Keep its old lit
    // fallback on the same scale as a neighboring one-texel sample.
    float untraced = filteredGap(0.4, 1.0, filterTexels);
    float clearance = maxClearance;
    float bias = heightRange.y / 510.0;
    float d = spacing;
    float best = 0.0;
    float bestGap = 0.0;
    float filterWidth = filterTexels * spacing;
    // Spend more samples where a texel spans several height increments.
    // Keep the pattern independent of the Sun's motion.
    float stepGrowth = mix(0.034, 0.16, smoothstep(0.25, 1.0, bias * 2.0 / spacing));
    // Keep the original 24-step endpoint even when the next step overshoots.
    // Only refinement reaches farther; the Sun-dependent limit can stop us early.
    float horizon = min(0.04, 213.97 * spacing);
    vec2 scale = vec2(2.0, 1.0) * heightTile.z;
    vec2 tile = mod(uv * scale, 4.0);
    vec2 tileRate = rate * scale;
    for (int i = 0; i < 64; ++i)
    {
        vec2 sampleUV = uv + d * rate;
        if (d > limit || sampleUV.y <= 0.0 || sampleUV.y >= 1.0)
            break;
        float e = local ? heightRange.x + heightRange.y * shadowHeight(tile + d * tileRate)
                        : elevation(uv, texel, d * rate, true);
        float gap = slope + 0.5 * d + (h + bias - e) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
        if (clearance <= -maxClearance)
            return -maxClearance;
        // Refine the actual horizon, independent of the interpolation filter.
        if (i == 0 || gap < bestGap)
        {
            bestGap = gap;
            best = d;
        }
        if (d >= horizon)
            break;
        d = min(horizon, d * (1.0 + stepGrowth) + spacing);
    }
    if (best == 0.0)
        return untraced;

    // The coarse march can straddle a narrow crest. Search between its
    // neighbors before interpolating the signed horizon gap across the mesh.
    float stepSize = (best * stepGrowth + spacing) * 0.25;
    for (int i = -3; i <= 3; ++i)
    {
        d = best + float(i) * stepSize;
        vec2 sampleUV = uv + d * rate;
        if (i == 0 || d < spacing || d > limit || sampleUV.y <= 0.0 || sampleUV.y >= 1.0)
            continue;
        float e = local ? heightRange.x + heightRange.y * shadowHeight(tile + d * tileRate)
                        : elevation(uv, texel, d * rate, true);
        float gap = slope + 0.5 * d + (h + bias - e) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
    }
    return max(clearance, -maxClearance);
}

float terrainLight(vec2 uv, vec2 texel, vec3 up, vec3 east, float c, float h, vec3 light)
{
    float vertical = dot(up, light);
    if (vertical <= 0.0 || vertical > 0.9999 || c < 0.01)
        return filteredGap(0.4, 1.0, 8.0);
    vec2 dir = vec2(dot(east, light), -dot(cross(up, east), light));
    float horizontal = length(dir);
    float slope = vertical / horizontal;
    vec2 rate = dir / (horizontal * terrainPi * vec2(2.0 * c, 1.0));
    float spacing = terrainPi * (heightTile.z > 0.0 ? 1.0 / (heightTile.z * heightTile.w) : texel.y);
    // Keep the first sample as the light rises above the highest terrain.
    // Include the three outward refinement taps (up to 240.4 texels).
    float limit = min(min(0.04, 241.0 * spacing), max(spacing, (heightRange.x + heightRange.y - h) / slope));
    if (insideDetail(uv, limit * rate))
        return traceHorizon(uv, texel, rate, slope, h, spacing, limit, true);
    return traceHorizon(uv, texel, rate, slope, h, spacing, limit, false);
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
