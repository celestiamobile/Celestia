// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(35) var shadowMap: texture_depth_2d;
@group(0) @binding(36) var shadowSampler: sampler_comparison;

fn compareLocalShadow(uv: vec2f, depth: f32) -> f32 {
    // Keep the receiver plane and near-map coordinates in light space.
    // Only texture addressing uses the framebuffer's inverted Y axis.
    return textureSampleCompareLevel(shadowMap, shadowSampler, vec2f(uv.x, 1.0 - uv.y), depth);
}

fn sampleLocalShadow(shadowPosition: vec3f, gradient: vec2f, baseBias: f32, cosine: f32, left: f32) -> f32 {
    let dimensions = vec2f(textureDimensions(shadowMap));
    let size = dimensions.y;
    let slopeBias = (abs(gradient.x) + abs(gradient.y)) / (256.0 * size);
    let bias = max(baseBias, min(slopeBias, p.nearAndScale.w * 0.000025 / max(abs(cosine), 0.1)));

    // Anchor the 2x2 comparison groups to the map, as in localshadow.glsl.
    let position = shadowPosition.xy * size;
    let center = floor(position - 0.5) + 0.5;
    let first = 2.0 * floor((center - 1.0) * 0.5) + 0.5;
    var weights: array<vec2f, 3>;
    var taps: array<vec2f, 3>;
    var total = vec2f(0);
    let last = vec2f(size - 0.5);
    for (var i = 0; i < 3; i++) {
        let lower = first + f32(2 * i);
        let d = (lower - position) * 0.5;
        let a = max(vec2f(0), 1.0 - d * d);
        let b = max(vec2f(0), 1.0 - (d + 0.5) * (d + 0.5));
        weights[i] = a * a + b * b;
        taps[i] = clamp(lower + b * b / max(weights[i], vec2f(1e-12)), vec2f(0.5), last);
        total += weights[i];
    }
    var visibility = 0.0;
    for (var y = 0; y < 3; y++) {
        for (var x = 0; x < 3; x++) {
            let lower = first + vec2f(f32(2 * x), f32(2 * y));
            let uv = vec2f(taps[x].x + left, taps[y].y) / dimensions;
            let nearest = clamp(lower + step(gradient, vec2f(0)), vec2f(0.5), last);
            let offset = min(0.0, dot(nearest - position, gradient)) / size;
            let weight = weights[x].x * weights[y].y / (total.x * total.y);
            visibility += weight * compareLocalShadow(uv, shadowPosition.z - bias + offset);
        }
    }
    // Recheck the central four texels with individual plane depths.
    var coverage = 0.0;
    for (var y = 0; y < 2; y++) {
        for (var x = 0; x < 2; x++) {
            let inner = center + vec2f(f32(x), f32(y));
            let blend = 1.0 - abs(inner - position);
            let tap = clamp(inner, vec2f(0.5), last);
            let uv = (tap + vec2f(left, 0)) / dimensions;
            let depth = shadowPosition.z + dot(tap - position, gradient) / size;
            coverage += blend.x * blend.y * (1.0 - compareLocalShadow(uv, depth - bias));
        }
    }
    return visibility * (1.0 - smoothstep(0.75, 1.0, coverage));
}

fn filterLocalShadow(position: vec3f, dx: vec3f, dy: vec3f, gradient: vec2f, bias: f32, cosine: f32, left: f32) -> f32 {
    let x = length(dx.xy);
    let y = length(dy.xy);
    let texels = (max(x, y) + min(x, y) / 3.0) * f32(textureDimensions(shadowMap).y);
    let count = select(4, 1, texels <= 2.0);
    let scale = 3.0 / max(24.0, texels);
    let a = (3.0 * dx + dy) * scale;
    let b = (dx - 3.0 * dy) * scale;
    var visibility = 0.0;
    for (var i = 0; i < count; i++) {
        var point = position;
        if count != 1 {
            let delta = select(b, a, i < 2);
            point += select(-delta, delta, (i & 1) == 0);
        }
        visibility += sampleLocalShadow(point, gradient, bias, cosine, left);
    }
    return visibility / f32(count);
}

fn meshShadow(v: Vertex, front: bool, skip: bool) -> f32 {
    let cosine = select(select(-v.shadow.w, v.shadow.w, front), 1.0, particleDiffuse);
    let size = f32(textureDimensions(shadowMap).y);
    var position = v.shadow.xyz + 0.5;
    var dx = vec3f(0);
    var dy = vec3f(0);
    if mesh {
        position = (p.shadowMatrix * vec4f(v.shadow.xyz, 1)).xyz;
        dx = (p.shadowMatrix * vec4f(dpdx(v.shadow.xyz), 0)).xyz;
        dy = (p.shadowMatrix * vec4f(-dpdy(v.shadow.xyz), 0)).xyz;
    }
    if skip || any(position < vec3f(0)) || any(position > vec3f(1)) { return 1.0; }
    let biasKm = max(0.02 * (1.0 - cosine) / size, 0.000025);
    let bias = max(p.nearAndScale.w * biasKm, 4.0 / 16777215.0);
    if !mesh {
        let h = vec2f(0.5, -0.5) / size;
        let z = position.z - bias;
        return 0.25 * (compareLocalShadow(position.xy + h.xx, z) + compareLocalShadow(position.xy + h.xy, z) +
                       compareLocalShadow(position.xy + h.yx, z) + compareLocalShadow(position.xy + h.yy, z));
    }
    let det = dx.x * dy.y - dx.y * dy.x;
    var gradient = vec2f(0);
    if abs(det) > 1e-20 {
        gradient = vec2f(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / det;
    }
    let scale = p.nearAndScale.z;
    let nearPosition = (position.xy - p.nearAndScale.xy) * scale + 0.5;
    let border = min(nearPosition, 1.0 - nearPosition);
    let nearWeight = select(0.0, smoothstep(0.0, 0.05, min(border.x, border.y) - 11.0 / size), scale > 0.0);
    var shadow = vec2f(0);
    if nearWeight < 1.0 {
        shadow.x = filterLocalShadow(position, dx, dy, gradient, bias, cosine, 0.0);
    }
    if nearWeight > 0.0 {
        let magnify = vec3f(scale, scale, 1);
        shadow.y = filterLocalShadow(vec3f(nearPosition, position.z), dx * magnify, dy * magnify,
                                     gradient / scale, bias, cosine, size);
    }
    return mix(shadow.x, shadow.y, nearWeight);
}
