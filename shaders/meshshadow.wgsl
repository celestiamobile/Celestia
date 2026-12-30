// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(21) var shadowMap: texture_depth_2d;
@group(0) @binding(22) var shadowSampler: sampler_comparison;

fn meshShadow(v: Vertex, front: bool, skip: bool) -> f32 {
    let cosine = select(-v.shadow.w, v.shadow.w, front);
    if skip || (!gltf && cosine <= 0.0) { return 1.0; }
    let clip = v.shadow.xyz;
    let uv = clip.xy * vec2f(0.5, -0.5) + 0.5;
    let depth = clip.z * 0.5 + 0.5 - max(0.005 * (1.0 - cosine), 0.0005);
    let texel = 1.0 / vec2f(textureDimensions(shadowMap));
    var sum = 0.0;
    for (var y = -0.5; y <= 0.5; y += 1.0) {
        for (var x = -0.5; x <= 0.5; x += 1.0) {
            sum += textureSampleCompareLevel(shadowMap, shadowSampler, uv + vec2f(x, y) * texel, depth);
        }
    }
    return 0.25 * sum;
}
