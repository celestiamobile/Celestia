// SPDX-License-Identifier: GPL-2.0-or-later
struct Galaxy {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    transform: mat4x4f,
    viewAxis: vec3f,
    fisheye: f32,
    logicalPixel: vec3f,
    maxSpriteRadius: f32,
    size: f32,
    brightness: f32,
    calibratedSamples: f32,
    cameraExposure: f32,
}
@group(0) @binding(0) var galaxyTex: texture_2d<f32>;
@group(0) @binding(1) var colorTex: texture_2d<f32>;
@group(0) @binding(2) var<uniform> galaxy: Galaxy;
@group(0) @binding(3) var galaxySampler: sampler;
@group(0) @binding(4) var colorSampler: sampler;

struct Sprite {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}

@vertex fn vs(@location(0) position: vec4f, @location(2) uv: vec2f,
              @location(8) attributes: vec4f, @builtin(instance_index) index: u32) -> Sprite {
    let calibrated = galaxy.calibratedSamples > 0;
    let extent = select(attributes.x, min(attributes.x, galaxy.maxSpriteRadius), calibrated);
    let s = galaxy.size * extent;
    let p = galaxy.transform * position;
    let distance2 = max(dot(p.xyz, p.xyz), s * s);
    let screenFrac = s * inverseSqrt(distance2);
    if screenFrac >= 0.1 || dot(galaxy.viewAxis, p.xyz) >= 0 {
        return Sprite(vec4f(0, 0, 0, 1), uv, vec4f(0));
    }

    let pixel = galaxy.logicalPixel;
    var clip = galaxy.mvp * p;
    var radius = screenFrac / pixel.z;
    if galaxy.fisheye != 0 {
        var eye = galaxy.modelView * p;
        let l = length(eye.xy);
        if l > 0 {
            eye = vec4f(eye.xy * (atan2(l, -eye.z) / 1.57079632679 / l), eye.zw);
        }
        clip = galaxy.projection * eye;
        let theta = length(clip.xy / pixel.xy) * pixel.z * 1.57079632679;
        radius *= sqrt(select(1.0, theta / sin(theta), theta > 0)) / 1.57079632679;
    } else {
        let slope = clamp(clip.xy / clip.w, vec2f(-1), vec2f(1)) * pixel.z / pixel.xy;
        radius *= pow(1.0 + dot(slope, slope), 0.75);
    }
    let tint = textureSampleLevel(colorTex, colorSampler, vec2f(attributes.y, 0), 0.0).rgb;
    var color: vec4f;
    if calibrated {
        radius = max(2.0, radius);
        var weight = clamp(galaxy.calibratedSamples - f32(index), 0.0, 1.0);
        weight *= 1.0 - smoothstep(0.05, 0.1, screenFrac);
        weight *= extent * extent / max(1.0, 2.0 * attributes.x / galaxy.maxSpriteRadius);
        let flux = galaxy.brightness * attributes.z * weight / distance2;
        color = vec4f((tint / tint.g) * (flux / (radius * radius)), 1);
    } else {
        color = vec4f(tint, (0.1 - screenFrac) * attributes.z * galaxy.brightness);
    }
    if galaxy.fisheye != 0 {
        let rim = 1.0 / pixel.z - length(clip.xy / pixel.xy);
        let fade = smoothstep(0.0, radius, rim);
        color *= select(vec4f(1, 1, 1, fade), vec4f(vec3f(fade), 1), calibrated);
    }
    let xy = clip.xy + (2.0 * uv - 1.0) * pixel.xy * radius * clip.w;
    let z = clamp(0.5 * (clip.z + clip.w), 0.0, clip.w);
    return Sprite(vec4f(xy, z, clip.w), uv, color);
}

@fragment fn fs(input: Sprite) -> SceneLight {
    if galaxy.calibratedSamples > 0 {
        let mask = max(0.0, 1.0 - length(2.0 * input.uv - 1.0));
        let light = input.color.rgb * (mask * (3.0 / 3.14159265) * galaxy.cameraExposure);
        return SceneLight(vec4f(min(light, vec3f(65504)), 0),
                          vec4f(min(light * physicalLightScale, vec3f(65504)), 0));
    }
    let alpha = input.color.a * textureSample(galaxyTex, galaxySampler, input.uv).r;
    return sceneLight(vec4f(input.color.rgb * galaxy.cameraExposure, alpha));
}
