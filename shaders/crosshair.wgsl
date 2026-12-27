// SPDX-License-Identifier: GPL-2.0-or-later
struct Crosshair {
    mvp: mat4x4f,
    color: vec4f,
    shape: vec4f,
    viewOrigin: vec4f,
}
@group(0) @binding(1) var<uniform> cursor: Crosshair;
@group(0) @binding(5) var depthTex: texture_depth_2d;

@vertex fn vs(@location(0) point: vec2f, @builtin(instance_index) arm: u32) -> @builtin(position) vec4f {
    let angle = (0.5 + f32(arm)) * 1.5707963267948966;
    let c = cos(angle);
    let s = sin(angle);
    let xy = point * cursor.shape.yz + vec2f(cursor.shape.x, 0);
    let p = cursor.mvp * vec4f(mat2x2f(c, s, -s, c) * xy, 0, 1);
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {
    if cursor.shape.w != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - cursor.viewOrigin.xy), 0) {
        discard;
    }
    return cursor.color;
}
