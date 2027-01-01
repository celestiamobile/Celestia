// SPDX-License-Identifier: GPL-2.0-or-later
struct SkyLine {
    mvp: mat4x4f,
    color: vec4f,
    width: vec2f,
    edge: f32,
    sceneScale: f32,
    annotation: vec4f,
}
@group(0) @binding(1) var<uniform> line: SkyLine;

fn lineLight(color: vec4f) -> SceneLight {
    return SceneLight(vec4f(color.rgb * line.sceneScale, color.a), vec4f(0));
}

fn project(point: vec3f) -> vec4f {
    let position = vec4f(point, 1.0);
    return line.mvp * position;
}

fn nativePosition(point: vec3f) -> vec4f {
    var p = project(point);
    // Match GL's lower-row tie break at exact horizontal boundaries.
    let halfHeight = line.width.y;
    if halfHeight > 0.0 && p.w > 0.0 && fract((1.0 - p.y / p.w) * halfHeight) == 0.0 {
        p.y -= p.w / (256.0 * halfHeight);
    }
    return vec4f(p.xy, sceneDepth(p.z, p.w), p.w);
}

fn widePosition(point: vec3f, other: vec3f, scale: f32) -> vec4f {
    let p = project(point);
    let q = project(other);
    // A collapsed strip vertex still shares triangles with its neighbors.
    let unexpanded = vec4f(p.xy, sceneDepth(p.z, p.w), p.w);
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
