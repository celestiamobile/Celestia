// SPDX-License-Identifier: GPL-2.0-or-later
struct SelectionPointer {
    modelView: mat4x4f,
    projection: mat4x4f,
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
    if arrow.shape.w != 0.0 {
        var eye = arrow.modelView * vec4f(pos, 1.0);
        let l = length(eye.xy);
        if l > 0.0 {
            let scale = atan2(l, -eye.z) / 1.57079632679 / l;
            eye = vec4f(eye.xy * scale, eye.zw);
        }
        p = arrow.projection * eye;
    }
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

@fragment fn fs() -> @location(0) vec4f {
    return arrow.color;
}
