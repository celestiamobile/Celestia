// SPDX-License-Identifier: GPL-2.0-or-later
struct MarkerInstance {
    mvp: mat4x4f,
    color: vec4f,
}
struct Crosshair {
    shape: vec4f,
    viewOrigin: vec4f,
    markers: array<MarkerInstance, 16>,
}
struct MarkerVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(flat) color: vec4f,
}
@group(0) @binding(1) var<uniform> cursor: Crosshair;
@group(0) @binding(5) var depthTex: texture_depth_2d;

@vertex fn vs(@location(0) vertex: vec4f, @builtin(instance_index) instance: u32) -> MarkerVertex {
    let point = vertex.xy;
    var position = point;
    if cursor.viewOrigin.z != 0 {
        let angle = (0.5 + f32(instance)) * 1.5707963267948966;
        let c = cos(angle);
        let s = sin(angle);
        let xy = point * cursor.shape.yz + vec2f(cursor.shape.x, 0);
        position = mat2x2f(c, s, -s, c) * xy;
    }
    let marker = cursor.markers[select(instance, 0u, cursor.viewOrigin.z != 0)];
    var p = marker.mvp * vec4f(position, 0, 1);
    // GL includes the lower horizontal edge at pixel-center ties; Metal includes the upper.
    let halfSize = cursor.shape.xy;
    if vertex.w != 0 && fract(round((1.0 - p.y) * halfSize.y * 256.0) / 256.0) == 0.5 {
        p = vec4f(p.xy - vertex.zw / (256.0 * halfSize), p.zw);
    }
    return MarkerVertex(vec4f(p.xy, 0.5 * (p.z + p.w), p.w), marker.color);
}

@fragment fn fs(input: MarkerVertex) -> @location(0) vec4f {
    let p = input.position;
    if cursor.shape.w != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - cursor.viewOrigin.xy), 0) {
        discard;
    }
    return input.color;
}
