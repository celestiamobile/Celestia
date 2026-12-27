// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(2) var<uniform> g: Globular;

@vertex fn vs(@location(0) position: vec4f, @location(2) attributes: vec4f,
              @location(3) corner: vec2f, @builtin(instance_index) index: u32) -> Sprite {
    let p = g.transform * position.xyz;
    let clip = project(vec4f(p, 1), g.modelView, g.projection, g.mvp, true);
    let tint = textureLoad(colorTex, vec2i(i32(round(attributes.z * 255.0)), 0), 0).rgb;
    let distance2 = max(dot(p + g.offset, p + g.offset), 1.0e-16);
    let weight = clamp(g.samples - f32(index), 0.0, 1.0);
    let color = vec4f(g.starLight * (tint / tint.g), attributes.x * attributes.x * weight / distance2);
    return Sprite(vec4f(clip.xy + corner * g.starRadius * clip.w, clip.zw), corner * 4.0, color);
}

@fragment fn fs(input: Sprite) -> SceneLight {
    let light = input.color.rgb * (input.color.a * exp(-0.5 * dot(input.uv, input.uv)));
    return SceneLight(halfLight(light * g.exposure, input.position.xy),
                      halfLight(light * (g.exposure * physicalLightScale), input.position.xy));
}
