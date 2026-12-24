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
uniform highp sampler2D heightFallback;
uniform vec4 heightParent; // tile origin, rows, outgoing survey weight
uniform highp int heightParentPages;
uniform vec4 heightTile;
uniform float heightWindowFade;
uniform highp int heightPages;
uniform highp int casterPages;
uniform vec2 heightRange;
uniform bool wideHeights;
uniform bool wideDetail;
uniform vec2 surveyRange;
uniform float heightLevels;
uniform vec3 terrainAxes;
uniform vec3 terrainEye;
const float terrainPi = 3.141592653589793;

float detailWeight(vec2 p, int mask)
{
    // Bilinear coverage cannot exceed 3/4 at a corner of a missing tile.
    // Start blending above that threshold so an absent page is never sampled.
    ivec2 i = ivec2(floor(p - 0.5));
    if (any(lessThan(i, ivec2(-1))) || any(greaterThan(i, ivec2(3))))
        return 0.0;
    int pages = mask >> ((i.y + 1) * 6 + i.x + 1);
    // Keep the interior of even an isolated tile at its measured height.
    // Interpolate residency only within 1/8 tile of the boundary.
    vec2 f = clamp(4.0 * fract(p - 0.5) - 1.5, 0.0, 1.0);
    float top = mix(float(pages & 1), float((pages >> 1) & 1), f.x);
    float bottom = mix(float((pages >> 6) & 1), float((pages >> 7) & 1), f.x);
    // Leave room for the half-texel filter footprint on both axes.
    return smoothstep(0.75 + 2.0 / heightTile.w, 1.0, mix(top, bottom, f.y));
}

float heightTap(vec4 value, bool atlas)
{
    // The base image uses luminance-alpha; streamed pages use RG8.
    return (atlas ? wideDetail : wideHeights) ? (256.0 * value.r + (atlas ? value.g : value.a)) / 257.0 : value.r;
}

// Preserve fractional heights when computing gradients at high zoom.
float filteredHeight(highp sampler2D heights, vec2 cell, bool atlas)
{
    vec2 f = fract(cell);
    ivec2 size = textureSize(heights, 0);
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
    float a = heightTap(texelFetch(heights, i, 0), atlas);
    float b = heightTap(texelFetch(heights, ivec2(j.x, i.y), 0), atlas);
    float c = heightTap(texelFetch(heights, ivec2(i.x, j.y), 0), atlas);
    float d = heightTap(texelFetch(heights, j, 0), atlas);
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float baseHeight(vec2 uv, vec2 texel, bool deep)
{
    if (deep || wideHeights)
    {
        vec2 size = vec2(textureSize(heightMap, 0));
        vec2 cell = vec2(fract(uv.x), uv.y) * size - 0.5;
        cell.y = clamp(cell.y, 0.0, size.y - 1.0);
        return filteredHeight(heightMap, cell, false);
    }
    vec2 baseUV = vec2(uv.x, clamp(uv.y, texel.y * 0.5, 1.0 - texel.y * 0.5));
    return textureLod(heightMap, baseUV, 0.0).r;
}

const float windowFadeStart = 0.65;

float windowWeight(vec2 uv, vec2 offsetUV, vec3 tile, int pages, float fade)
{
    vec2 scale = vec2(2.0, 1.0) * tile.z;
    vec2 p = (uv * scale - floor(tile.xy)) + offsetUV * scale;
    p.x = mod(p.x, scale.x);
    // Only rolling windows need an observer-centered fade. A fixed
    // survey already fades at missing pages through detailWeight.
    vec2 offset = abs(p - fract(tile.xy) - 1.5);
    float edge = tile.z == 2.0 ? offset.y : max(offset.x, offset.y);
    return detailWeight(p, pages) * (1.0 - fade * smoothstep(windowFadeStart, 1.0, edge));
}

float atlasHeight(highp sampler2D atlas, float rows, vec2 uv, vec2 offsetUV, bool deep)
{
    vec2 scale = vec2(2.0, 1.0) * rows;
    // Apply the gradient offset within the repeating atlas, not at planet scale.
    float value;
    if (deep || wideDetail)
    {
        vec2 cell = (mod(uv * scale, 4.0) + offsetUV * scale) * heightTile.w;
        value = filteredHeight(atlas, cell - 0.5, true);
    }
    else
        value = textureLod(atlas, uv * scale * (heightTile.w / vec2(textureSize(atlas, 0))), 0.0).r;
    return surveyRange.x + surveyRange.y * value;
}

bool hasTerrainParent()
{
    return heightTile.z > 0.0 && heightParent.z > 0.0 && heightParent.w == 0.0;
}

float outsideWindow(vec2 uv)
{
    vec2 scale = vec2(2.0, 1.0) * heightTile.z;
    vec2 p = uv * scale - heightTile.xy - 1.5;
    p.x -= scale.x * round(p.x / scale.x);
    return max(0.0, max(abs(p.x), abs(p.y)) - 1.0);
}

// Preserve the parent normal footprint when the rolling layer becomes resident.
vec2 terrainStep(vec2 uv, vec2 texel)
{
    if (heightTile.z == 0.0)
        return texel;
    float stepSize = 1.0 / (heightTile.z * heightTile.w);
    if (hasTerrainParent())
    {
        float weight = windowWeight(uv, vec2(0.0), heightTile.xyz, heightPages, heightWindowFade);
        stepSize = mix(1.0 / (heightParent.z * heightTile.w), stepSize, weight);
    }
    return vec2(0.5, 1.0) * stepSize;
}

float elevation(vec2 uv, vec2 texel, vec2 offsetUV, bool deep, bool outgoing)
{
    if (heightTile.z == 0.0)
        return heightRange.x + heightRange.y * baseHeight(uv + offsetUV, texel, deep);

    // The outgoing survey occupies the parent sampler. Sample it alone
    // by leaving the entire polar-weighted footprint to the parent.
    float width = sin(terrainPi * clamp(uv.y + offsetUV.y, 0.0, 1.0)) * heightTile.w;
    float polar = smoothstep(1.0, 16.0, width);
    float fine = outgoing ? 0.0 : polar * windowWeight(uv, offsetUV, heightTile.xyz, heightPages, heightWindowFade);
    // A caster beside a camera page must not change its residency fade.
    if (casterPages != 0)
        fine = max(fine, polar * windowWeight(uv, offsetUV, heightTile.xyz, casterPages, 0.0));
    float value = fine > 0.0 ? fine * atlasHeight(heightDetail, heightTile.z, uv, offsetUV, deep) : 0.0;
    float remaining = 1.0 - fine;
    if (fine < polar && (outgoing || hasTerrainParent()))
    {
        float parent = (polar - fine) * windowWeight(uv, offsetUV, heightParent.xyz, heightParentPages, 0.0);
        if (parent > 0.0)
            value += parent * atlasHeight(heightFallback, heightParent.z, uv, offsetUV, deep);
        remaining -= parent;
    }
    if (remaining > 0.0)
        value += remaining * baseHeight(uv + offsetUV, texel, deep);
    return heightRange.x + heightRange.y * value;
}

// A footprint inside four resident pages needs no per-sample coverage checks.
bool insideWindow(vec2 uv, vec2 delta, vec3 window, int mask, float fade)
{
    if (window.z == 0.0)
        return false;
    vec2 scale = vec2(2.0, 1.0) * window.z;
    vec2 p = uv * scale - floor(window.xy);
    p.x = mod(p.x, scale.x);
    vec2 q = p + delta * scale;
    if (fade != 0.0)
    {
        vec2 center = fract(window.xy) + 1.5;
        vec2 extent = max(abs(p - center), abs(q - center));
        if (max(extent.x, extent.y) >= windowFadeStart)
            return false;
    }
    ivec2 i = ivec2(clamp(floor((p + q) * 0.5 - 0.5), 0.0, 2.0));
    int pages = mask >> ((i.y + 1) * 6 + i.x + 1);
    vec2 edge = max(abs(p - vec2(i) - 1.0), abs(q - vec2(i) - 1.0));
    float pole = min(uv.y, 1.0 - uv.y) - abs(delta.y);
    // Leave the 1/8-page blend margin and the polar fade to elevation().
    return (pages & 0xc3) == 0xc3 && max(edge.x, edge.y) < 0.875 && pole * heightTile.w > 8.0;
}

bool insideDetail(vec2 uv, vec2 delta)
{
    return insideWindow(uv, delta, heightTile.xyz, heightPages, heightWindowFade);
}

vec2 terrainGradient(vec2 uv, vec2 texel, vec2 delta, float radius, float c, bool outgoing)
{
    // Aim for four height increments between samples to limit
    // quantization noise. Cap the longitude step near the poles.
    float spacing = 2.0 * heightRange.y / (heightLevels * terrainPi * radius);
    delta = max(delta, min(vec2(0.25), spacing * vec2(0.5 / c, 1.0)));
    bool local = !outgoing && insideDetail(uv - delta, 2.0 * delta);
    // Beyond 2^24 columns a texel offset can disappear in global float UVs.
    bool deep = (outgoing ? heightParent.z : heightTile.z) * heightTile.w > 8388608.0;
    vec4 heights;
    for (int i = 0; i < 4; ++i)
    {
        vec2 d = i < 2 ? vec2(delta.x, 0.0) : vec2(0.0, delta.y);
        vec2 stepUV = (i & 1) == 0 ? d : -d;
        vec2 tap = deep ? uv : uv + stepUV;
        vec2 offsetUV = deep ? stepUV : vec2(0.0);
        heights[i] = local ? heightRange.x + heightRange.y * atlasHeight(heightDetail, heightTile.z, tap, offsetUV, deep)
                           : elevation(tap, texel, offsetUV, deep, outgoing);
    }
    return (heights.xz - heights.yw) / (delta * radius);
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
};

// Sine and cosine of a fraction of a turn. Built-in precision varies by GPU
// and can displace planet-scale terrain by over 100 meters. The quadrant split
// is exact, so the poles and the longitude seam are too.
vec2 turnSinCos(float turn)
{
    float quadrant = round(turn * 4.0);
    float x = (turn * 4.0 - quadrant) * (0.5 * terrainPi);
    float x2 = x * x;
    float s = x + x * x2 * (-1.6666654611e-1 + x2 * (8.3321608736e-3 - x2 * 1.9515295891e-4));
    float c = 1.0 + x2 * (-0.5 + x2 * (4.166664568298827e-2 + x2 * (-1.388731625493765e-3 + x2 * 2.443315711809948e-5)));
    int i = int(quadrant) & 3;
    vec2 v = (i & 1) == 0 ? vec2(s, c) : vec2(c, -s);
    return i < 2 ? v : -v;
}

TerrainPoint terrainPoint(vec2 uv)
{
    vec2 lon = turnSinCos(uv.x);
    vec2 lat = turnSinCos(0.25 - 0.5 * uv.y);
    float c = lat.y;
    vec3 in_Normal = vec3(c * lon.y, lat.x, -c * lon.x);
    vec3 in_Tangent = vec3(-lon.x, 0.0, -lon.y);
    vec2 texel = 1.0 / vec2(textureSize(heightMap, 0));
    float h = elevation(uv, texel, vec2(0.0), false, false);
    float axisLength = length(terrainAxes * in_Normal);
    float radius = 1.0 + h / axisLength;
    vec3 pointPosition = in_Normal * radius;
)glsl";

inline constexpr std::string_view TerrainVertex = R"glsl(
    return TerrainPoint(pointPosition, in_Normal, in_Tangent);
}

TerrainPoint terrainVertex(ivec2 grid, vec2 uv, vec2 stepUV, out vec3 offset)
{
    int weights = int(terrainPatch.w) >> 4;
    int shift = grid.x == 0 ? 3 : grid.x == 16 ? 6 : grid.y == 0 ? 9 : grid.y == 16 ? 12 : 0;
    float weight = float((weights >> shift) & 7) * 0.125;
    // Odd grid points bisect a parent edge or its bottom-left to
    // top-right diagonal. Interpolate in eye-relative coordinates.
    ivec2 delta = (grid & 1) * ivec2(1, -1);
    bool moving = weight > 0.0;
    // One call site avoids inlining the full height and lighting path three
    // times, even for settled vertices that only need the center sample.
    int count = moving && any(notEqual(delta, ivec2(0))) ? 3 : 1;
    vec2 d = vec2(delta) * stepUV;
    TerrainPoint point;
    vec3 parentOffset = vec3(0.0);
    vec3 parentNormal = vec3(0.0);
    for (int i = 0; i < count; ++i)
    {
        TerrainPoint p = terrainPoint(i == 0 ? uv : (i == 1 ? uv - d : uv + d));
        if (i == 0)
            point = p;
        else
        {
            parentOffset += p.position - terrainEye;
            parentNormal += p.normal;
        }
    }
    offset = point.position - terrainEye;
    if (count == 3)
    {
        offset = mix(offset, parentOffset * 0.5, weight);
        point.position = offset + terrainEye;
        point.normal = mix(point.normal, parentNormal * 0.5, weight);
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

inline constexpr std::string_view TerrainShadow = R"glsl(
uniform highp sampler2DShadow terrainWide;
uniform highp sampler2DShadow terrainNear;
uniform vec4 terrainShadowParams; // relative near center, magnification, width/depth
uniform float terrainDetailWeight;

float terrainPCF(highp sampler2DShadow depths, vec2 uv, float z, float size)
{
    // Pair adjacent tent weights in each dimension. One hardware comparison
    // interpolates four taps, continuously as the light crosses a texel.
    const int radius = 4;
    vec2 p = uv * size - 0.5;
    vec2 origin = floor(p);
    vec2 f = p - origin;
    float sum = 0.0;
    for (int j = 1 - radius; j <= radius; j += 2)
    {
        for (int i = 1 - radius; i <= radius; i += 2)
        {
            vec2 d = vec2(i, j) - f;
            vec2 a = float(radius) - abs(d);
            vec2 b = float(radius) - abs(d + 1.0);
            vec2 w = a + b;
            vec2 delta = d + b / w;
            sum += w.x * w.y * textureLod(depths, vec3(uv + delta / size, z), 0.0);
        }
    }
    return sum / float(radius * radius * radius * radius);
}

float terrainVisibility(vec3 direct)
{
    vec3 p = terrainLightCoord.xyz;
    float border = 0.5 - max(max(abs(p.x - 0.5), abs(p.y - 0.5)), abs(p.z - 0.5));
    if (terrainShadowParams.w == 0.0 || border <= 0.0 || all(equal(direct, vec3(0.0))))
        return 1.0;
    float size = float(textureSize(terrainWide, 0).x);
    float depthScale = terrainShadowParams.w;
    // The caster already accounts for slope across the filter. Keep a
    // common receiver depth even on nearly edge-on triangles.
    float slope = 1.0 / max(abs(terrainLightCoord.w), 0.2);
    float limit = depthScale * slope / size;
    float scale = terrainShadowParams.z;
    vec2 nearUV = (p.xy - 0.5 - terrainShadowParams.xy) * scale + 0.5;
    float edge = 0.5 - max(abs(nearUV.x - 0.5), abs(nearUV.y - 0.5));
    float weight = scale > 0.0 ? terrainDetailWeight * smoothstep(0.005, 0.08, edge) : 0.0;
    // Adjacent triangles can have different slopes within the filter.
    float bias = 3.0 * limit;
    float z = p.z - 4.0 / 16777215.0; // four depth24 steps
    float wide = 1.0, detail = 1.0;
    if (weight < 1.0)
        wide = terrainPCF(terrainWide, p.xy, z - bias, size);
    if (weight > 0.0)
        detail = terrainPCF(terrainNear, nearUV, z - bias / scale, size);
    return mix(1.0, mix(wide, detail, weight), smoothstep(0.0, 0.05, border));
}
)glsl";

// Authored normals use the datum tangent frame (east, north, up), not the displaced slope.
inline constexpr std::string_view RegionCoverage = R"glsl(
uniform highp int regionalBase[64];
uniform highp int baseColumns, regionalPages, regionalParent;

// Residency controls the fade. Adjacent resident pages can have different owners.
float regionOwner(vec2 uv, vec3 tile, highp int owners)
{
    ivec2 page = ivec2(floor(uv * vec2(2.0, 1.0) * tile.z) - floor(tile.xy)) & 3;
    return float((owners >> (4 * page.y + page.x)) & 1);
}
)glsl";

inline constexpr std::string_view RegionSlopeWeight = R"glsl(
    slopeCoverage = 0.0;
    if (regionLoaded.y == 0.0)
    {
        int row = min(int(uv.y * float(baseColumns / 2)), baseColumns / 2 - 1);
        int cell = row * baseColumns + int(fract(uv.x) * float(baseColumns));
        slopeCoverage = float((regionalBase[cell / 32] >> (cell % 32)) & 1);
        if (heightTile.z > 0.0)
        {
            float coverage = slopeCoverage;
            if (hasTerrainParent())
                coverage = mix(coverage, regionOwner(uv, heightParent.xyz, regionalParent),
                               windowWeight(uv, vec2(0.0), heightParent.xyz, heightParentPages, 0.0));
            coverage = mix(coverage, regionOwner(uv, heightTile.xyz, regionalPages),
                           windowWeight(uv, vec2(0.0), heightTile.xyz, heightPages, heightWindowFade));
            float width = sin(terrainPi * clamp(uv.y, 0.0, 1.0)) * heightTile.w;
            slopeCoverage = mix(slopeCoverage, coverage, smoothstep(1.0, 16.0, width));
        }
    }
)glsl";

inline constexpr std::string_view RegionNormal = R"glsl(
    float authored = regionLoaded.y;
    vec3 regional = vec3(0.0);
    if (authored > 0.0)
    {
        regional.xy = 2.0 * texture(regionTex1, regionUV1).rg - 1.0;
        regional.z = sqrt(max(0.0, 1.0 - dot(regional.xy, regional.xy)));
    }
)glsl";

inline constexpr std::string_view RegionNormalBlend = R"glsl(
    vec3 east = vec3(nposition.z, 0.0, -nposition.x);
    east = dot(east, east) > 0.0 ? normalize(east) : vec3(0.0, 0.0, -1.0);
    N = N * (1.0 - authored) + mat3(east, cross(east, nposition), nposition) * regional;
)glsl";

// An authored normal map already represents relief in the ellipsoid frame.
// Only derive slopes from elevation if no such map is present.
inline constexpr std::string_view TerrainNormal = R"glsl(
    if (c > 0.00001 && heightRange.y > 0.0)
    {
        vec2 delta = terrainStep(uv, texel);
        if (hasTerrainParent())
        {
            // A parent texel can span several fine tiles. Keep normal taps
            // local near the fade, but retain parent spacing farther away.
            vec2 scale = vec2(2.0, 1.0) * heightTile.z;
            delta = min(delta, max(0.03125, outsideWindow(uv)) / scale);
        }
        float outgoingWeight = heightTile.z > 0.0 ? heightParent.w : 0.0;
        vec2 gradient = vec2(0.0);
        if (outgoingWeight < 1.0)
            gradient = terrainGradient(uv, texel, delta, radius, c, false);
        if (outgoingWeight > 0.0)
        {
            // Differentiate each survey at its own spacing. Moving the taps
            // during a fade can introduce slopes absent from either endpoint.
            float oldRadius = 1.0 + elevation(uv, texel, vec2(0.0), false, true) / axisLength;
            vec2 stepUV = vec2(0.5, 1.0) / (heightParent.z * heightTile.w);
            gradient = mix(gradient, terrainGradient(uv, texel, stepUV, oldRadius, c, true), outgoingWeight);
        }
        vec3 north = cross(in_Normal, in_Tangent);
        in_Normal = normalize(in_Normal - in_Tangent * (gradient.x / (4.0 * terrainPi * c))
                              + north * (gradient.y / (2.0 * terrainPi)));
    }
)glsl";
}
