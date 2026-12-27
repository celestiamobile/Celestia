// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(2) var<uniform> t: Tidal;

@vertex fn vs(@location(3) corner: vec2f) -> Profile {
    return profileVertex(t, corner, vec4f(t.diffuseLight, 1));
}

@fragment fn fs(input: Profile) -> SceneLight {
    if fisheye && dot(input.lens, input.lens) > 1.0 {
        discard;
    }
    let p = input.uv * t.kingProfile.x;
    let profile = max(inverseSqrt(1.0 + dot(p, p)) - t.kingProfile.y, 0.0);
    let light = input.color.rgb * (t.kingProfile.z * profile * profile);
    return SceneLight(halfLight(light * t.exposure, input.position.xy),
                      halfLight(light * (t.exposure * physicalLightScale), input.position.xy));
}
