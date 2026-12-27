// SPDX-License-Identifier: GPL-2.0-or-later
struct Star {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    viewportRcp: vec2f,
    pointScale: f32,
    fisheye: f32,
    exposure: f32,
    meterScale: f32,
    distant: f32,
    padding: f32,
}
@group(0) @binding(1) var<uniform> star: Star;

struct Billboard {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(flat) color: vec4f,
}

@vertex fn vs(@location(0) corner: vec2f, @location(2) uv: vec2f,
              @location(7) size: f32, @location(8) color: vec4f,
              @location(15) center: vec3f) -> Billboard {
    let anchor = vec4f(center, 1.0);
    var clip = star.mvp * anchor;
    if star.fisheye != 0.0 {
        var eye = star.modelView * anchor;
        let l = length(eye.xy);
        if l > 0.0 {
            let scale = atan2(l, -eye.z) / 1.57079632679 / l;
            eye = vec4f(eye.xy * scale, eye.zw);
        }
        clip = star.projection * eye;
    }
    // Distant stars use native points on macOS GL, limited to 64 pixels.
    // Nearby oversized stars and halos use unrestricted billboards.
    let spriteSize = select(size, min(size, 64.0), star.distant != 0.0);
    // Aliased GL points round half up; textured sprites retain fractional sizes.
    let diameter = select(spriteSize, floor(star.pointScale + 0.5), star.pointScale > 0.0);
    let extent = max(diameter, 1.0) * star.viewportRcp;
    if star.pointScale > 0.0 && clip.w > 0.0 {
        // Snap the lower-left corner once, including ties within half a
        // 1/256-pixel raster step. All four corners then lie on pixel edges.
        let pixel = 2.0 * star.viewportRcp;
        let lower = (clip.xy / clip.w + 1.0 - extent) / pixel;
        let origin = ceil(lower - (0.5 + 0.5 / 256.0));
        clip = vec4f((origin * pixel + extent - 1.0) * clip.w, clip.zw);
    }
    let position = vec4f(clip.xy + corner * extent * clip.w, 0.5 * (clip.z + clip.w), clip.w);
    return Billboard(position, vec2f(uv.x, 1.0 - uv.y), color);
}

@group(0) @binding(0) var starTex: texture_2d<f32>;
@group(0) @binding(2) var starSampler: sampler;

@fragment fn fs(input: Billboard) -> SceneLight {
    var result = input.color;
    if star.pointScale == 0.0 {
        result *= textureSample(starTex, starSampler, input.uv);
    }
    return sceneLight(vec4f(result.rgb * star.exposure, result.a));
}
