// SPDX-License-Identifier: GPL-2.0-or-later
struct SkyLine {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    color: vec4f,
    width: vec2f,
    edge: f32,
    fisheye: f32,
}
@group(0) @binding(1) var<uniform> line: SkyLine;

fn project(point: vec3f) -> vec4f {
    let position = vec4f(point, 1.0);
    if line.fisheye == 0.0 {
        return line.mvp * position;
    }
    var eye = line.modelView * position;
    let l = length(eye.xy);
    if l > 0.0 {
        let scale = atan2(l, -eye.z) / 1.57079632679 / l;
        eye = vec4f(eye.xy * scale, eye.zw);
    }
    return line.projection * eye;
}

