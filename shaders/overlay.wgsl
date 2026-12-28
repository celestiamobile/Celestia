// SPDX-License-Identifier: GPL-2.0-or-later
struct Overlay {
    mvp: mat4x4f,
    colors: array<vec4f, 4>,
    uvOffset: vec4f,
}
@group(0) @binding(1) var<uniform> overlay: Overlay;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}

@vertex fn vs(@builtin(vertex_index) vertex: u32) -> Vertex {
    let i = array<u32, 6>(0, 1, 2, 0, 2, 3)[vertex];
    let corner = array(vec2f(0, 0), vec2f(1, 0), vec2f(1, 1), vec2f(0, 1))[i];
    let p = overlay.mvp * vec4f(corner, 0, 1);
    let uv = vec2f(corner.x, 1 - corner.y) + overlay.uvOffset.xy;
    return Vertex(vec4f(p.xy, 0.5 * (p.z + p.w), p.w), uv, overlay.colors[i]);
}
