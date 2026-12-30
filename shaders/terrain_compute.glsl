// SPDX-License-Identifier: GPL-2.0-or-later

#define TERRAIN_COMPUTE
#define TERRAIN_SHADOWS
#define HAS_TEXTURE_GATHER
layout(local_size_x = 64) in;
layout(std140, binding = 0) uniform ShadowParams
{
    vec3 light_direction[1];
    vec3 terrainAxes;
    vec2 heightRange;
    float heightLevels;
    bool wideHeights;
    vec4 heightTile;
    vec4 heightParent;
    vec2 surveyRange;
    float heightWindowFade;
    bool wideDetail;
    int heightPages;
    int heightParentPages;
};
layout(std430, binding = 1) readonly buffer Patches { vec4 patches[]; };
layout(rgba16f, binding = 2) writeonly uniform highp image2D horizons;
layout(binding = 8) uniform highp sampler2D heightMap;
layout(binding = 9) uniform highp sampler2D heightDetail;
layout(binding = 11) uniform highp sampler2D heightFallback;
const float terrainPenumbra = 0.006;
#include "terrain.glsl"

void main()
{
    ivec2 id = ivec2(gl_GlobalInvocationID.xy);
    if (id.x >= 289)
        return;
    vec4 tile = patches[id.y];
    ivec2 grid = ivec2(id.x % 17, id.x / 17);
    vec2 uv = tile.xy + vec2(grid) * (tile.z * vec2(0.5, 1.0));
    // Half floats represent all 11-bit integers exactly.
    uint bits = floatBitsToUint(terrainPoint(uv, grid).clearance);
    imageStore(horizons, id, vec4(float(bits & 2047u), float((bits >> 11u) & 2047u), float(bits >> 22u), 0.0));
}
