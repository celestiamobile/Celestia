// SPDX-License-Identifier: GPL-2.0-or-later

struct MeshPoint {
    clip: vec4f,
    uv: vec2f,
    fade: f32,
}

fn meshPoint(clip: vec4f, pos: vec4f, id: u32, size: f32, pixelScale: vec3f, uv: vec2f) -> MeshPoint {
    var point = MeshPoint(clip, uv, 1.0);
    var diameter = pixelScale.z * size;
    if sized {
        diameter /= length((p.modelView * pos).xyz);
        point.fade = min(1.0, diameter * diameter);
    }
    // Point size is mesh-wide, but only point groups expand into quads.
    if billboard {
        let corner = vec2f(f32(id & 1u), f32(id >> 1u)) * 2.0 - 1.0;
        if pointUV {
            point.uv = corner * vec2f(0.5, -0.5) + 0.5;
        }
        diameter = clamp(floor(diameter + 0.5), 1.0, 64.0);
        let offset = (corner * diameter - vec2f(0, 2.0 / 256.0)) * pixelScale.xy;
        point.clip = vec4f(clip.xy + offset * clip.w, clip.zw);
    }
    return point;
}
