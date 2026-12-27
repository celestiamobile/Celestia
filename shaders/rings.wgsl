// SPDX-License-Identifier: GPL-2.0-or-later

struct Ring {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    ambient: vec4f,
    eye: vec4f,
    dimensions: vec4f,
    farPlane: vec4f,
    settings: vec4f,
    fromPixel: mat3x3f,
    direction: array<vec4f, 4>,
    diffuse: array<vec4f, 4>,
    s: array<vec4f, 4>,
    t: array<vec4f, 4>,
}

@group(0) @binding(0) var diffTex: texture_2d<f32>;
@group(0) @binding(1) var ringSampler: sampler;
@group(0) @binding(2) var<uniform> p: Ring;

struct Vertex {
    @builtin(position) clip: vec4f,
    @location(0) position: vec3f,
    @location(1) u: f32,
}

fn vertex(pos: vec3f, u: f32) -> Vertex {
    let point = pos * (p.dimensions.x + p.dimensions.y * u);
    var clip = p.mvp * vec4f(point, 1);
    if fisheye {
        var eye = p.modelView * vec4f(point, 1);
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = p.projection * eye;
    }
    if p.settings.y > 0 { clip.z = 0; }
    clip.z = 0.5 * (clip.z + clip.w);
    return Vertex(clip, point, u);
}

@fragment fn fs(v: Vertex) -> SceneLight {
    if p.settings.y > 0 { return sceneLight(vec4f(0)); }
    var point = v.position;
    var u = v.u;
    if screen {
        let m = p.fromPixel;
        var h = m * vec3f(floor(v.clip.xy) + 0.5, 1);
        if h.z <= 0 {
            h += 0.5 * (sign(m[0].z) * m[0] + sign(m[1].z) * m[1]);
        }
        let xy = h.xy / select(h.z, 1.0, h.z == 0);
        point = vec3f(xy.x, 0, xy.y);
        u = (length(xy) - p.dimensions.x) / p.dimensions.y;
    }
    let color = sampleRing(u);
    if dot(p.farPlane, vec4f(point, 1)) < 0 { discard; }
    let eye = p.eye.xyz;
    let ray = point - eye;
    var alpha = color.a;
    if p.dimensions.z != 0 {
        let a = dot(ray, ray);
        let b = dot(eye, ray);
        let c = dot(eye, eye) - p.dimensions.w * p.dimensions.w;
        let behind = b < 0 && a + b > 0 && b * b >= a * c;
        if behind == (p.dimensions.z > 0) { alpha = 0; }
    }
    var diff = p.ambient.rgb;
    let view = normalize(-ray);
    for (var i = 0u; i < lightCount; i++) {
        let light = p.direction[i].xyz;
        var intensity = (dot(light, view) + 1) * 0.5;
        if light.y * view.y < 0 { intensity *= 1 - color.a; }
        if p.settings.x != 0 && dot(point, light) < 0 {
            let q = vec4f(point, 1);
            let center = vec2f(dot(p.s[i], q), dot(p.t[i], q));
            intensity *= 1 - clamp((2 * length(center - 0.5) - 1) * p.settings.x, 0.0, 1.0);
        }
        diff += intensity * p.diffuse[i].rgb;
    }
    return sceneLight(vec4f(color.rgb * diff * p.ambient.w, alpha));
}
