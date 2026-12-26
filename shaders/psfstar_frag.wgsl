// SPDX-License-Identifier: GPL-2.0-or-later
@fragment fn fs(@location(0) offset: vec2f,
                @location(1) @interpolate(flat) tintPeak: vec4f,
                @location(2) @interpolate(flat) profile: vec4f,
                @location(3) @interpolate(flat) limbFade: vec4f) -> @location(0) vec4f {
    let px = length(offset);
    let peak = tintPeak.w;
    let radius = profile.x;
    let p04 = profile.y;
    if p04 == 0.0 {
        return vec4f(tintPeak.rgb * (max(1.0 - px / radius, 0.0) * peak), 1.0);
    }
    if px >= radius {
        discard;
    }
    var value = peak;
    if px > 0.0 {
        let s = max((p04 / px - profile.z) * profile.w, 0.0);
        value = min(s * s * sqrt(s), peak);
    }
    var brightness = value * limbFade.y;
    if px < limbFade.x && peak > 1.0 {
        let t = sqrt(sqrt(sqrt(1.0 - px / limbFade.x)));
        brightness = max(mix(limbFade.z, peak, t) * limbFade.w, limbFade.z * limbFade.y);
    }
    return vec4f(tintPeak.rgb * brightness, 1.0);
}
