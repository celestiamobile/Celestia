// SPDX-License-Identifier: GPL-2.0-or-later

struct Depth {
    mvp: mat4x4f,
    mask: vec4f,
}

@group(0) @binding(0) var baseMap: texture_2d<f32>;
@group(0) @binding(1) var baseSampler: sampler;
@group(0) @binding(2) var<uniform> p: Depth;

struct Vertex {
    @builtin(position) clip: vec4f,
    @location(0) uvAlpha: vec3f,
}

fn vertex(pos: vec3f, uv: vec2f, alpha: f32, id: u32) -> Vertex {
    var clip = p.mvp * vec4f(pos, 1);
    clip.z = (clip.z + clip.w) * 0.5;
    if billboard {
        let corner = vec2f(f32(id & 1u), f32(id >> 1u)) * 2.0 - 1.0;
        clip = vec4f(clip.xy + corner * p.mask.w * clip.w, clip.zw);
    }
    return Vertex(clip, vec3f(uv, alpha));
}

@fragment fn fs(v: Vertex) {
    if masked && v.uvAlpha.z * p.mask.y * baseAlpha(v.uvAlpha.xy) < p.mask.x { discard; }
}
