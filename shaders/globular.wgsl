// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(2) var<uniform> g: Globular;

@vertex fn vs(@location(0) position: vec4f, @location(2) attributes: vec4f, @location(3) corner: vec2f) -> Sprite {
    let p = g.transform * position.xyz;
    let clip = project(vec4f(p, 1), g.modelView, g.projection, g.mvp, true);
    let br = 2.0 * g.brightness;
    let size = br * attributes.x * g.scale * min(length(p + g.offset) / 100.0, 1.0);
    let tint = textureSampleLevel(colorTex, colorSampler, vec2f(attributes.z, 0), 0.0).rgb;
    let alpha = min(1.0, br * (1.0 - g.pixelWeight * attributes.y));
    // Native GL points clip at the center, round their diameter and include
    // the opposite horizontal edge at pixel-center ties.
    if any(abs(clip.xy) > vec2f(clip.w)) {
        return Sprite(vec4f(0, 0, 0, 1), vec2f(0), vec4f(0));
    }
    let diameter = clamp(floor(size + 0.5), 1.0, 64.0);
    let xy = clip.xy - vec2f(0, 2.0 / 256.0) * g.starRadius * clip.w + corner * diameter * g.starRadius * clip.w;
    return Sprite(vec4f(xy, clip.zw), corner * vec2f(0.5, -0.5) + 0.5, vec4f(tint, alpha));
}

@fragment fn fs(input: Sprite) -> SceneLight {
    let alpha = input.color.a * textureSample(maskTex, maskSampler, input.uv).r;
    return sceneLight(vec4f(input.color.rgb * g.exposure, alpha));
}
