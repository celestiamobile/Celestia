// SPDX-License-Identifier: GPL-2.0-or-later

layout(std140) uniform SurfacePsf
{
    highp vec4 rect;
    highp vec2 axis;
    highp vec2 across;
    highp vec3 radiance;
    highp float cosPhase;
    highp float depth;
    highp float radius;
    highp float extent;
};
