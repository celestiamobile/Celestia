// SPDX-License-Identifier: GPL-2.0-or-later
struct SkyLine {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    color: vec4f,
    width: vec2f,
    edge: f32,
    fisheye: f32,
    annotation: vec4f,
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

fn nativePosition(point: vec3f) -> vec4f {
    var p = project(point);
    // Metal picks the row above an exact horizontal boundary; GL picks the row below.
    let halfHeight = line.width.y;
    if halfHeight > 0.0 && p.w > 0.0 && fract((1.0 - p.y / p.w) * halfHeight) == 0.0 {
        p.y -= p.w / (256.0 * halfHeight);
    }
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

fn widePosition(point: vec3f, other: vec3f, scale: f32) -> vec4f {
    let p = project(point);
    let q = project(other);
    // A collapsed strip vertex still shares triangles with its neighbors.
    let unexpanded = vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
    if p.w == 0.0 || q.w == 0.0 {
        return unexpanded;
    }
    let center = p.xy / p.w;
    let direction = q.xy / q.w - center;
    if all(direction == vec2f(0.0)) {
        return unexpanded;
    }
    let delta = normalize(direction);
    let offset = vec2f(delta.y, -delta.x) * line.width * scale;
    return vec4f((center + offset) * p.w, unexpanded.zw);
}

fn wideColor(color: vec4f, side: f32) -> vec4f {
    let halfPx = fwidth(side) * 0.5;
    let coverage = 1.0 - smoothstep(line.edge - halfPx, line.edge + halfPx, abs(side));
    return vec4f(color.rgb, color.a * coverage);
}
