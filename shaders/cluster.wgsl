// SPDX-License-Identifier: GPL-2.0-or-later
struct Globular {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    transform: mat3x3f,
    offset: vec3f,
    exposure: f32,
    starLight: vec3f,
    samples: f32,
    starRadius: vec2f,
    brightness: f32,
    pixelWeight: f32,
    scale: f32,
}

struct Tidal {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    screenAxes: vec4f,
    diffuseLight: vec3f,
    exposure: f32,
    kingProfile: vec3f,
    brightness: f32,
    pixelWeight: f32,
}

@group(0) @binding(0) var colorTex: texture_2d<f32>;
@group(0) @binding(1) var maskTex: texture_2d<f32>;
@group(0) @binding(3) var colorSampler: sampler;
@group(0) @binding(4) var maskSampler: sampler;

struct Sprite {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}

// Match fragment.glsl's stochastic rounding to RGBA16F subnormal spacing.
fn halfLight(light: vec3f, pixel: vec2f) -> vec4f {
    let seed = fract(52.9829189 * fract(dot(pixel, vec2f(0.06711056, 0.00583715))));
    const units = 16777216.0;
    return vec4f(floor(min(light, vec3f(65504)) * units + seed) / units, 0);
}

fn project(p: vec4f, modelView: mat4x4f, projection: mat4x4f, mvp: mat4x4f, point: bool) -> vec4f {
    var clip = mvp * p;
    if fisheye {
        var eye = modelView * p;
        if point && eye.z >= 0 {
            return vec4f(0, 0, -1, 1);
        }
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = projection * eye;
    }
    clip.z = clamp(0.5 * (clip.z + clip.w), 0.0, abs(clip.w));
    return clip;
}

struct Profile {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
    @location(2) lens: vec2f,
}

fn profileVertex(t: Tidal, corner: vec2f, color: vec4f) -> Profile {
    let clip = project(vec4f(0, 0, 0, 1), t.modelView, t.projection, t.mvp, false);
    let axes = mat2x2f(t.screenAxes.xy, t.screenAxes.zw);
    let xy = clip.xy + (axes * corner) * clip.w;
    let lens = xy / vec2f(t.projection[0][0], t.projection[1][1]);
    return Profile(vec4f(xy, clip.zw), corner, color, lens);
}
