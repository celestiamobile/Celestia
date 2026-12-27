// SPDX-License-Identifier: GPL-2.0-or-later
struct PsfStar {
    modelView: mat4x4f,
    projection: mat4x4f,
    mvp: mat4x4f,
    viewportRcp: vec2f,
    pointRadius: f32,
    pointScale: f32,
    a: f32,
    b: f32,
    minVisRad: f32,
    meterScale: f32,
    glow: f32,
    fisheye: f32,
    padding: vec2f,
}
@group(0) @binding(0) var<uniform> psf: PsfStar;

struct Billboard {
    @builtin(position) position: vec4f,
    @location(0) offset: vec2f,
    @location(1) @interpolate(flat) tintPeak: vec4f,
    @location(2) @interpolate(flat) profile: vec4f,
    @location(3) @interpolate(flat) limbFade: vec4f,
    @location(4) @interpolate(flat) meterPeak: f32,
}

@vertex fn vs(@location(0) corner: vec2f, @location(2) uv: vec2f,
              @location(8) color: vec4f, @location(9) peaks: vec2f,
              @location(14) limbFade: vec2f, @location(15) center: vec3f) -> Billboard {
    let anchor = vec4f(center, 1.0);
    var clip = psf.mvp * anchor;
    if psf.fisheye != 0.0 {
        var eye = psf.modelView * anchor;
        let l = length(eye.xy);
        if l > 0.0 {
            let scale = atan2(l, -eye.z) / 1.57079632679 / l;
            eye = vec4f(eye.xy * scale, eye.zw);
        }
        clip = psf.projection * eye;
        if eye.z >= 0.0 {
            clip.w = -1.0;
        }
    }
    // Convert GL's clamped anchor depth to WebGPU's [0, w] interval.
    clip.z = clamp(0.5 * (clip.z + clip.w), 0.0, max(clip.w, 0.0));
    var radius = psf.pointRadius;
    var p04 = 0.0;
    var valLimb = 0.0;
    var alphaFade = 0.0;
    if psf.glow != 0.0 {
        p04 = pow(peaks.x, 0.4);
        let threshold = psf.minVisRad / max(limbFade.y, 0.001);
        radius = min(p04 / (psf.a + pow(threshold, 0.4) / psf.b), p04 / psf.a);
        var fadeExp = 10.0;
        if limbFade.x > 0.0 {
            let s = max(p04 / limbFade.x - psf.a, 0.0) * psf.b;
            valLimb = min(s * s * sqrt(s), peaks.x);
            if valLimb > 0.0 {
                fadeExp = 1.0 + log2(peaks.x / valLimb);
            }
        }
        alphaFade = pow(limbFade.y, fadeExp);
    }
    // GL points cover at least one pixel without changing the logical PSF radius.
    let extent = max(2.0 * radius * psf.pointScale, 1.0) * psf.viewportRcp;
    return Billboard(vec4f(clip.xy + corner * extent * clip.w, clip.zw),
                     (uv - 0.5) * 2.0 * radius, vec4f(color.rgb, peaks.x),
                     vec4f(radius, p04, psf.a, psf.b), vec4f(limbFade, valLimb, alphaFade),
                     select(0.0, peaks.y, psf.glow == 0.0));
}
