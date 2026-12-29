#ifndef TERRAIN_COMPUTE
layout(location = 0) in vec4 terrainPatch;
uniform highp sampler2D heightMap;
uniform highp sampler2D heightDetail;
uniform highp sampler2D heightFallback;
#ifndef TERRAIN_DEPTH
uniform vec4 heightParent; // tile origin, rows, outgoing survey weight
uniform highp int heightParentPages;
uniform vec4 heightTile;
uniform float heightWindowFade;
uniform highp int heightPages;
uniform vec2 heightRange;
uniform bool wideHeights;
uniform bool wideDetail;
uniform vec2 surveyRange;
uniform float heightLevels;
uniform vec3 terrainAxes;
uniform vec3 terrainEye;
#endif
#ifdef STORED_HORIZONS
uniform highp sampler2D horizons;
uniform highp int horizonStart;
#endif
#endif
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

// Filtering R8 directly can round the interpolated height to a whole
// elevation step. A moving shadow ray needs the fractional height.
float filteredHeight(highp sampler2D heights, vec2 cell, bool atlas)
{
    vec2 f = fract(cell);
    ivec2 size = textureSize(heights, 0);
#ifdef HAS_TEXTURE_GATHER
    // Gather at the cell center so rounding cannot select a different footprint.
    if (atlas || !wideHeights)
    {
        vec2 center = (floor(cell) + 1.0) / vec2(size);
        vec4 taps = textureGather(heights, center);
        if (atlas && wideDetail)
            taps = (256.0 * taps + textureGather(heights, center, 1)) / 257.0;
        return mix(mix(taps.w, taps.z, f.x), mix(taps.x, taps.y, f.x), f.y);
    }
#endif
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

float shadowHeight(vec2 tile)
{
    return surveyRange.x + surveyRange.y * filteredHeight(heightDetail, tile * heightTile.w - 0.5, true);
}

float baseHeight(vec2 uv, vec2 texel, bool shadowRay)
{
    if (shadowRay || wideHeights)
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

float windowWeight(vec2 uv, vec2 offsetUV, vec3 tile, int pages, float fade, bool resident)
{
    vec2 scale = vec2(2.0, 1.0) * tile.z;
    vec2 p = (uv * scale - floor(tile.xy)) + offsetUV * scale;
    p.x = mod(p.x, scale.x);
    // Only rolling windows need an observer-centered fade. A fixed
    // survey already fades at missing pages through detailWeight.
    vec2 offset = abs(p - fract(tile.xy) - 1.5);
    float edge = tile.z == 2.0 ? offset.y : max(offset.x, offset.y);
    float coverage = resident ? 1.0 : detailWeight(p, pages);
    return coverage * (1.0 - fade * smoothstep(windowFadeStart, 1.0, edge));
}

float windowWeight(vec2 uv, vec2 offsetUV, vec3 tile, int pages, float fade)
{
    return windowWeight(uv, offsetUV, tile, pages, fade, false);
}

float atlasHeight(highp sampler2D atlas, float rows, vec2 uv, vec2 offsetUV, bool shadowRay)
{
    vec2 scale = vec2(2.0, 1.0) * rows;
    // Apply the ray offset within the repeating atlas, not at planet scale.
    float value;
    if (shadowRay || wideDetail)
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

// Keep the normal footprint and shadow reach of distant parent terrain
// unchanged when the rolling layer becomes resident.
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

float elevation(vec2 uv, vec2 texel, vec2 offsetUV, bool shadowRay, bool outgoing)
{
    if (heightTile.z == 0.0)
        return heightRange.x + heightRange.y * baseHeight(uv + offsetUV, texel, shadowRay);

    // During a downgrade the samplers swap roles. Preserve the outgoing
    // detail's coarse coverage before falling back to the global map.
    float width = sin(terrainPi * clamp(uv.y + offsetUV.y, 0.0, 1.0)) * heightTile.w;
    float polar = smoothstep(1.0, 16.0, width);
    float old = outgoing ? windowWeight(uv, offsetUV, heightParent.xyz, heightParentPages, 0.0) : 0.0;
    float available = outgoing && heightParent.w >= 0.0 ? 0.0 : polar * (1.0 - old);
    float fine = available > 0.0 ? available * windowWeight(uv, offsetUV, heightTile.xyz, heightPages, heightWindowFade) : 0.0;
    float value = fine > 0.0 ? fine * atlasHeight(heightDetail, heightTile.z, uv, offsetUV, shadowRay) : 0.0;
    float parent = polar * old;
    if (fine < polar && hasTerrainParent())
        parent = (polar - fine) * windowWeight(uv, offsetUV, heightParent.xyz, heightParentPages, 0.0);
    if (parent > 0.0)
        value += parent * atlasHeight(heightFallback, heightParent.z, uv, offsetUV, shadowRay);
    float remaining = 1.0 - fine - parent;
    if (remaining > 0.0)
        value += remaining * baseHeight(uv + offsetUV, texel, shadowRay);
    return heightRange.x + heightRange.y * value;
}

float elevation(vec2 uv, vec2 texel, vec2 offsetUV, bool shadowRay)
{
    return elevation(uv, texel, offsetUV, shadowRay, false);
}

// A footprint inside resident pages needs no per-sample coverage checks.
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
    // Only require columns and rows touched by the footprint plus its
    // 1/8-page blend margin, even for an isolated survey tile.
    vec2 lo = min(p, q) - vec2(i);
    vec2 hi = max(p, q) - vec2(i);
    int needed = (lo.x > 1.125 ? 0x82 : hi.x < 0.875 ? 0x41 : 0xc3)
               & (lo.y > 1.125 ? 0xc0 : hi.y < 0.875 ? 0x03 : 0xc3);
    float pole = min(uv.y, 1.0 - uv.y) - abs(delta.y);
    return (pages & needed) == needed && all(greaterThan(lo, vec2(0.125))) &&
           all(lessThan(hi, vec2(1.875))) && pole * heightTile.w > 8.0;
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

#ifndef TERRAIN_COMPUTE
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

#ifdef TERRAIN_SHADOWS
out vec4 terrainClearance;
#endif
#endif
#ifdef TERRAIN_SHADOWS
#include "terrain_shadow.glsl"
#endif

struct TerrainPoint
{
    vec3 position;
    vec3 normal;
    vec3 tangent;
    float clearance;
    float parentClearance;
    float weight;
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

TerrainPoint terrainPoint(vec2 uv, ivec2 grid)
{
    vec2 lon = turnSinCos(uv.x);
    vec2 lat = turnSinCos(0.25 - 0.5 * uv.y);
    float c = lat.y;
    vec3 in_Normal = vec3(c * lon.y, lat.x, -c * lon.x);
    vec3 in_Tangent = vec3(-lon.x, 0.0, -lon.y);
    vec2 texel = 1.0 / vec2(textureSize(heightMap, 0));
    float h = elevation(uv, texel, vec2(0.0), false);
    float axisLength = length(terrainAxes * in_Normal);
    float radius = 1.0 + h / axisLength;
    vec3 pointPosition = in_Normal * radius;
    float clearance = 0.0;
#ifdef TERRAIN_SHADOWS
#ifdef STORED_HORIZONS
    if (horizonStart >= 0)
    {
        ivec2 cell = ivec2(grid.y * 17 + grid.x, horizonStart + gl_InstanceID);
        uvec3 bits = uvec3(texelFetch(horizons, cell, 0).xyz);
        clearance = uintBitsToFloat(bits.x | (bits.y << 11) | (bits.z << 22));
    }
    else
#endif
    clearance = terrainLight(uv, texel, in_Normal, in_Tangent, c, h, light_direction[0]);
#endif
#ifdef DERIVE_NORMALS
    // Authored normals replace the slope, except for shadow-map bias.
#if defined(REGION_NORMAL) && !defined(SHADOW_MAP)
    if (regionLoaded.y == 0.0)
#endif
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
        float outgoingWeight = heightTile.z > 0.0 ? abs(heightParent.w) : 0.0;
        vec2 gradient = vec2(0.0);
        if (outgoingWeight < 1.0)
            gradient = terrainGradient(uv, texel, delta, radius, c, false);
        if (outgoingWeight > 0.0)
        {
            // Differentiate each survey at its own spacing. Moving the taps
            // during a fade can introduce slopes absent from either endpoint.
            float oldRadius = 1.0 + elevation(uv, texel, vec2(0.0), false, true) / axisLength;
            vec2 stepUV = vec2(0.5, 1.0) / (heightParent.z * heightTile.w);
            if (heightParent.w < 0.0)
                stepUV = mix(delta, stepUV, windowWeight(uv, vec2(0.0), heightParent.xyz, heightParentPages, 0.0));
            gradient = mix(gradient, terrainGradient(uv, texel, stepUV, oldRadius, c, true), outgoingWeight);
        }
        vec3 north = cross(in_Normal, in_Tangent);
        in_Normal = normalize(in_Normal - in_Tangent * (gradient.x / (4.0 * terrainPi * c))
                              + north * (gradient.y / (2.0 * terrainPi)));
    }
#endif
    return TerrainPoint(pointPosition, in_Normal, in_Tangent, clearance, clearance, 0.0);
}

#ifndef TERRAIN_COMPUTE
TerrainPoint terrainVertex(ivec2 grid, vec2 uv, vec2 stepUV, out vec3 offset)
{
    int weights = int(terrainPatch.w) >> 4;
    int shift = grid.x == 0 ? 3 : grid.x == 16 ? 6 : grid.y == 0 ? 9 : grid.y == 16 ? 12 : 0;
    float weight = float((weights >> shift) & 7) * 0.125;
    // Odd grid points bisect a parent edge or its bottom-left to
    // top-right diagonal. Interpolate in eye-relative coordinates.
    ivec2 delta = (grid & 1) * ivec2(1, -1);
#ifdef TERRAIN_SHADOWS
    // Keep both horizons on the one-cell border until the edge settles.
    bool moving = (weights & 7) != 0 ||
                  (grid.x <= 1 && (weights & (7 << 3)) != 0) ||
                  (grid.x >= 15 && (weights & (7 << 6)) != 0) ||
                  (grid.y <= 1 && (weights & (7 << 9)) != 0) ||
                  (grid.y >= 15 && (weights & (7 << 12)) != 0);
#else
    bool moving = weight > 0.0;
#endif
    // One call site avoids inlining the full height and lighting path three
    // times, even for settled vertices that only need the center sample.
    int count = moving && any(notEqual(delta, ivec2(0))) ? 3 : 1;
    vec2 d = vec2(delta) * stepUV;
    TerrainPoint point;
    vec3 parentOffset = vec3(0.0);
    vec3 parentNormal = vec3(0.0);
    float parentClearance = 0.0;
    for (int i = 0; i < count; ++i)
    {
        TerrainPoint p = terrainPoint(i == 0 ? uv : (i == 1 ? uv - d : uv + d),
                                      i == 0 ? grid : (i == 1 ? grid - delta : grid + delta));
        if (i == 0)
            point = p;
        else
        {
            parentOffset += p.position - terrainEye;
            parentNormal += p.normal;
            parentClearance += p.clearance;
        }
    }
    offset = point.position - terrainEye;
    if (count == 3)
    {
        if (weight > 0.0)
        {
            offset = mix(offset, parentOffset * 0.5, weight);
            point.position = offset + terrainEye;
            point.normal = mix(point.normal, parentNormal * 0.5, weight);
        }
        point.parentClearance = parentClearance * 0.5;
        point.weight = weight;
    }
    return point;
}
#endif

#ifdef REGIONAL_SLOPES
uniform highp int regionalBase[64];
uniform highp int baseColumns, regionalPages, regionalParent;

// Residency controls the fade. Adjacent resident pages can have different owners.
float regionOwner(vec2 uv, vec3 tile, highp int owners)
{
    ivec2 page = ivec2(floor(uv * vec2(2.0, 1.0) * tile.z) - floor(tile.xy)) & 3;
    return float((owners >> (4 * page.y + page.x)) & 1);
}
#endif
