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
uniform mat4 heightWeights;
uniform vec2 heightRange;
uniform vec3 terrainAxes;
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
    vec2 f = fract(p - 0.5);
    float top = mix(resident(i), resident(i + ivec2(1, 0)), f.x);
    float bottom = mix(resident(i + ivec2(0, 1)), resident(i + ivec2(1, 1)), f.x);
    // Leave room for the half-texel filter footprint on both axes.
    return smoothstep(0.75 + 0.5 / heightTile.w, 1.0, mix(top, bottom, f.y));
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
        // Keep the outer fade centered on the observer, not the tile grid.
        // At a window shift both the incoming and outgoing strips are zero.
        vec2 offset = abs(p - fract(heightTile.xy) - 1.5);
        float edge = heightTile.z == 2.0 ? offset.y : max(offset.x, offset.y);
        // Longitudinal detail collapses to a point at the poles. Fade before
        // one entire tile projects to less than a grid cell in latitude.
        float width = sin(terrainPi * clamp(uv.y, 0.0, 1.0)) * heightTile.w;
        float weight = detailWeight(p) * smoothstep(1.0, 16.0, width) * (1.0 - smoothstep(0.65, 1.0, edge));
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

inline constexpr std::string_view TerrainVertex = R"glsl(
    vec2 uv = terrainUV();
    vec4 in_TexCoord0 = vec4(uv, 0.0, 1.0);
    float lon = (2.0 * terrainPi) * fract(uv.x);
    float lat = terrainPi * (0.5 - uv.y);
    float c = (uv.y == 0.0 || uv.y == 1.0) ? 0.0 : cos(lat);
    vec3 in_Normal = vec3(c * cos(lon), sin(lat), -c * sin(lon));
    vec3 in_Tangent = vec3(-sin(lon), 0.0, -cos(lon));
    vec2 texel = 1.0 / vec2(textureSize(heightMap, 0));
    float radius = 1.0 + elevation(uv, texel) / length(terrainAxes * in_Normal);
    vec4 in_Position = vec4(in_Normal * radius, 1.0);
)glsl";

// An authored normal map already represents relief in the ellipsoid frame.
// Only derive slopes from elevation if no such map is present.
inline constexpr std::string_view TerrainNormal = R"glsl(
    if (c > 0.00001)
    {
        vec2 delta = heightTile.z > 0.0 ? vec2(0.5, 1.0) / (heightTile.z * heightTile.w) : texel;
        float du = elevation(uv + vec2(delta.x, 0.0), texel) - elevation(uv - vec2(delta.x, 0.0), texel);
        float dv = elevation(uv + vec2(0.0, delta.y), texel) - elevation(uv - vec2(0.0, delta.y), texel);
        vec3 north = cross(in_Normal, in_Tangent);
        in_Normal = normalize(in_Normal - in_Tangent * (du / (4.0 * terrainPi * radius * c * delta.x))
                              + north * (dv / (2.0 * terrainPi * radius * delta.y)));
    }
)glsl";
}
