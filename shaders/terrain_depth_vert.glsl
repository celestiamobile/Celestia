// SPDX-License-Identifier: GPL-2.0-or-later

layout(std140) uniform TerrainDepth
{
    mat4 terrainModel;
    vec3 terrainAxes;
    vec3 terrainEye;
    vec2 heightRange;
    float heightLevels;
    float baseWide;
    vec4 heightTile;
    vec4 heightParent;
    vec2 surveyRange;
    float heightWindowFade;
    float detailWide;
    highp int heightPages;
    highp int heightParentPages;
};
#define TERRAIN_DEPTH
#define wideHeights (baseWide != 0.0)
#define wideDetail (detailWide != 0.0)
#include "terrain.glsl"

void main()
{
    ivec2 grid = terrainGrid();
    vec2 stepUV = terrainPatch.z * vec2(0.5, 1.0);
    vec2 uv = terrainPatch.xy + vec2(grid) * stepUV;
    vec3 offset;
    terrainVertex(grid, uv, stepUV, offset);
    gl_Position = terrainModel * vec4(offset, 1.0);
}
