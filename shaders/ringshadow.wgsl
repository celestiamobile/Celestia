// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(19) var ringTex: texture_2d<f32>;
@group(0) @binding(20) var ringSampler: sampler;
fn ringVisibility(u: f32, i: u32) -> f32 {
    if u < 0.0 || u > 1.0 { return 1.0; }
    let lod = p.env.ringLOD[i];
    let uv = vec2f(u, 0);
    if mesh {
        // GL meshes use a transparent radial border. Weight each mip's edge texel before blending.
        let last = textureNumLevels(ringTex) - 1u;
        let lo = min(u32(lod), last);
        let hi = min(lo + 1u, last);
        let edge = min(u, 1.0 - u);
        let highWeight = 0.5 + edge * f32(textureDimensions(ringTex, hi).x);
        if highWeight < 1.0 {
            let lowWeight = min(1.0, 0.5 + edge * f32(textureDimensions(ringTex, lo).x));
            let a = textureSampleLevel(ringTex, ringSampler, uv, f32(lo)).a;
            let b = textureSampleLevel(ringTex, ringSampler, uv, f32(hi)).a;
            return 1.0 - mix(a * lowWeight, b * highWeight, fract(lod));
        }
    }
    return 1.0 - textureSampleLevel(ringTex, ringSampler, uv, lod).a;
}
