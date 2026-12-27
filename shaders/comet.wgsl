// SPDX-License-Identifier: GPL-2.0-or-later

struct Comet {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    colorFade: vec4f,
}
@group(0) @binding(1) var<uniform> p: Comet;

struct Vertex {
    @builtin(position) clip: vec4f,
    @location(0) shade: f32,
}

@vertex fn vs(@location(0) position: vec3f, @location(1) brightness: f32) -> Vertex {
    var clip = p.mvp * vec4f(position, 1);
    if fisheye {
        var eye = p.modelView * vec4f(position, 1);
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = p.projection * eye;
    }
    clip.z = 0.5 * (clip.z + clip.w);
    return Vertex(clip, brightness * p.colorFade.a);
}

@fragment fn fs(v: Vertex) -> SceneLight {
    return sceneLight(vec4f(p.colorFade.rgb, v.shade));
}
