// SPDX-License-Identifier: GPL-2.0-or-later

struct Surface {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    ambient: vec4f,
    eye: vec4f,
    direction: array<vec4f, 4>,
    diffuse: array<vec4f, 4>,
    uv: array<vec4f, 2>,
    exposure: f32,
    meshWeight: f32,
}

@group(0) @binding(0) var tex0: texture_2d<f32>;
@group(0) @binding(1) var tex1: texture_2d<f32>;
@group(0) @binding(2) var<uniform> p: Surface;
@group(0) @binding(3) var sampler0: sampler;
@group(0) @binding(4) var sampler1: sampler;

struct Vertex {
    @builtin(position) clip: vec4f,
    @location(0) normal: vec3f,
    @location(1) tangent: vec3f,
    @location(2) uv: vec4f,
}

fn vertex(pos: vec3f, uv: vec2f, tangent: vec3f) -> Vertex {
    var clip = p.mvp * vec4f(pos, 1);
    if fisheye {
        var eye = p.modelView * vec4f(pos, 1);
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = p.projection * eye;
    }
    clip.z = 0.5 * (clip.z + clip.w);
    return Vertex(clip, pos, tangent, vec4f(p.uv[0].xy + p.uv[0].zw * uv, p.uv[1].xy + p.uv[1].zw * uv));
}

fn shade(v: Vertex, color: vec4f, texel: vec4f) -> vec4f {
    let N = normalize(v.normal);
    var n = N;
    var eye = normalize(p.eye.xyz - N);
    var toTangent: mat3x3f;
    if bump {
        let T = normalize(v.tangent);
        toTangent = transpose(mat3x3f(T, -cross(N, T), N));
        eye = toTangent * eye;
        n = texel.xyz * 2.0 - 1.0;
        if compressed {
            let xy = texel.ag * 2.0 - 1.0;
            n = vec3f(xy, sqrt(max(0.0, 1.0 - dot(xy, xy))));
        }
    }
    let NV = dot(n, normalize(eye));
    var diff = p.ambient.rgb;
    for (var i = 0u; i < lightCount; i++) {
        var L = p.direction[i].xyz;
        var facing = 1.0;
        if bump {
            L = toTangent * L;
            facing = saturate(L.z * 8.0);
        }
        let NL = max(0.0, dot(L, n));
        var cosine = NL;
        if p.eye.w != 0.0 {
            // McEwen lunar-Lambert phase law, as in surface_lighting.glsl.
            let phase = degrees(acos(clamp(dot(eye, L), -1.0, 1.0)));
            let limb = 1.0 + phase * (-0.019 + phase * (0.242e-3 - phase * 1.46e-6));
            cosine = mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), p.eye.w * max(limb, 0.0));
        }
        diff += cosine * facing * p.diffuse[i].rgb;
    }
    var rgb = color.rgb * mix(p.ambient.rgb, diff, p.meshWeight);
    if star {
        rgb *= vec3f(1.0) - (1.0 - NV) * vec3f(0.56, 0.61, 0.72);
    }
    return vec4f(rgb * p.exposure, color.a * p.ambient.a);
}
