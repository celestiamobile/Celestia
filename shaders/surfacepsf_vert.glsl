// SPDX-License-Identifier: GPL-2.0-or-later

uniform vec4 rect;
uniform float depth;
out vec2 uv;

void main()
{
    uv = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    gl_Position = vec4(rect.xy + uv * rect.zw, depth, 1.0);
}
