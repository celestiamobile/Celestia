// SPDX-License-Identifier: GPL-2.0-or-later
struct Emissive {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    diffuse: vec4f,
    emission: vec4f,
    pixel: vec2f,
    pointScale: f32,
    exposure: f32,
}

@group(0) @binding(0) var tex0: texture_2d<f32>;
@group(0) @binding(1) var tex1: texture_2d<f32>;
@group(0) @binding(2) var<uniform> p: Emissive;
@group(0) @binding(3) var sampler0: sampler;
@group(0) @binding(4) var sampler1: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) color: vec4f,
    @location(1) uv: vec2f,
}

fn vertex(pos: vec4f, id: u32, tint: vec3f, size: f32, uv: vec2f) -> Vertex {
    var clip = p.mvp * pos;
    if fisheye {
        var eye = p.modelView * pos;
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = p.projection * eye;
    }
    clip.z = 0.5 * (clip.z + clip.w);
    var v = Vertex(clip, vec4f(tint, p.diffuse.a), uv);
    // Point size is mesh-wide, but only point groups expand into quads.
    var diameter = p.pointScale * size;
    if sized {
        diameter /= length((p.modelView * pos).xyz);
        v.color.a *= min(1.0, diameter * diameter);
    }
    if billboard {
        let corner = vec2f(f32(id & 1u), f32(id >> 1u)) * 2.0 - 1.0;
        if pointUV {
            v.uv = corner * vec2f(0.5, -0.5) + 0.5;
        }
        diameter = clamp(floor(diameter + 0.5), 1.0, 64.0);
        let offset = (corner * diameter - vec2f(0, 2.0 / 256.0)) * p.pixel;
        v.position = vec4f(clip.xy + offset * clip.w, clip.zw);
    }
    return v;
}
