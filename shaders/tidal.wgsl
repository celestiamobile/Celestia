// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(2) var<uniform> t: Tidal;

@vertex fn vs(@location(3) corner: vec2f) -> Profile {
    let tint = textureSampleLevel(colorTex, colorSampler, vec2f(0), 0.0).rgb;
    return profileVertex(t, corner, vec4f(tint, min(1.0, 2.0 * t.brightness * t.pixelWeight)));
}

@fragment fn fs(input: Profile) -> SceneLight {
    let alpha = input.color.a * textureSample(maskTex, maskSampler, input.uv * 0.5 + 0.5).r;
    if fisheye && dot(input.lens, input.lens) > 1.0 {
        discard;
    }
    return sceneLight(vec4f(input.color.rgb * t.exposure, alpha));
}
