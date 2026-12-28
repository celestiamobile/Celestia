// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(21) var shadowMap: texture_depth_2d;
@group(0) @binding(22) var shadowSampler: sampler_comparison;

// Golden-angle spiral, fixed in light space to avoid frame-to-frame noise.
const shadowRotation = mat2x2f(-0.737369, 0.675490, -0.675490, -0.737369);

fn meshShadow(v: Vertex, front: bool) -> f32 {
    let clip = v.shadow.xyz;
    let plane = cross(dpdx(clip), dpdy(clip));
    let cosine = select(-v.shadow.w, v.shadow.w, front);
    if !gltf && cosine <= 0.0 { return 1.0; }
    let uv = clip.xy * vec2f(0.5, -0.5) + 0.5;
    let depth = clip.z * 0.5 + 0.5 - max(0.005 * (1.0 - cosine), 0.0005);
    let size = vec2f(textureDimensions(shadowMap));
    let texel = 1.0 / size;
    // The orthographic map spans the same distance in UV and depth.
    // apparentSize is sin(angular radius); project the stellar limb with tan.
    let r = p.shadowLightRadius;
    let spread = r * inverseSqrt(max(1.0 - r * r, 1e-6));
    // Bound the sparse search in map space, independent of shadow resolution.
    let search = min(depth * spread, 0.02);
    if search > texel.x && abs(plane.z) > 0.0 {
        // Follow the receiver plane so a sloping face doesn't shadow itself.
        let slope = vec2f(-plane.x, plane.y) / plane.z;
        var gap = 0.0;
        var count = 0.0;
        var direction = vec2f(1, 0);
        for (var i = 0u; i < 12u; i++) {
            let offset = direction * (search * sqrt(f32(i) / 12.0));
            direction = shadowRotation * direction;
            let coord = floor((uv + offset) * size);
            if any(coord < vec2f(0)) || any(coord >= size) { continue; }
            let blocker = textureLoad(shadowMap, vec2i(coord), 0);
            let delta = (coord + 0.5) * texel - uv;
            if blocker < min(depth, depth + dot(slope, delta)) {
                gap += depth - blocker;
                count += 1.0;
            }
        }
        let radius = min(search, spread * gap / max(count, 1.0));
        if radius > texel.x {
            var visibility = 0.0;
            direction = vec2f(1, 0);
            for (var i = 0u; i < 32u; i++) {
                let offset = direction * (radius * sqrt((f32(i) + 0.5) / 32.0));
                direction = shadowRotation * direction;
                visibility += textureSampleCompareLevel(shadowMap, shadowSampler, uv + offset,
                                                        depth + dot(slope, offset));
            }
            return visibility / 32.0;
        }
    }
    var sum = 0.0;
    for (var y = -0.5; y <= 0.5; y += 1.0) {
        for (var x = -0.5; x <= 0.5; x += 1.0) {
            sum += textureSampleCompareLevel(shadowMap, shadowSampler, uv + vec2f(x, y) * texel, depth);
        }
    }
    return 0.25 * sum;
}
