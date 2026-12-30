// SPDX-License-Identifier: GPL-2.0-or-later
struct SelectionPointer {
    mvp: mat4x4f,
    color: vec4f,
    u: vec4f,
    v: vec4f,
    shape: vec4f,
}
@group(0) @binding(1) var<uniform> arrow: SelectionPointer;

@vertex fn vs(@location(0) point: vec2f) -> @builtin(position) vec4f {
    let xy = point * arrow.shape.x;
    let s = arrow.shape.y;
    let c = arrow.shape.z;
    let pos = (xy.x * c - xy.y * s + arrow.u.w) * arrow.u.xyz
            + (xy.x * s + xy.y * c + arrow.v.w) * arrow.v.xyz;
    var p = arrow.mvp * vec4f(pos, 1.0);
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

@fragment fn fs() -> @location(0) vec4f {
    return arrow.color;
}
