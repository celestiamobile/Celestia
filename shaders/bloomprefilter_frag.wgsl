@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(2) var linearSampler: sampler;

fn safeTexel(p: vec2i, size: vec2i) -> vec3f {
    let c = textureLoad(tex, clamp(p, vec2i(0), size - 1), 0).rgb;
    if (any((bitcast<vec3u>(c) & vec3u(0x7fffffffu)) > vec3u(0x7f800000u))) {
        return vec3f(0);
    }
    return clamp(c, vec3f(0), vec3f(65504));
}

fn sampleHDR(uv: vec2f, size: vec2i) -> vec3f {
    let c = textureSampleLevel(tex, linearSampler, uv, 0).rgb;
    if (all((bitcast<vec3u>(c) & vec3u(0x7fffffffu)) < vec3u(0x7f800000u))) {
        return clamp(c, vec3f(0), vec3f(65504));
    }
    let coord = uv * vec2f(size) - 0.5;
    let p = vec2i(floor(coord));
    let f = fract(coord);
    return mix(mix(safeTexel(p, size), safeTexel(p + vec2i(1, 0), size), f.x),
               mix(safeTexel(p + vec2i(0, 1), size), safeTexel(p + 1, size), f.x), f.y);
}

fn weighted(c: vec3f) -> vec4f {
    return vec4f(c, 1) / (1.0 + max(c.x, max(c.y, c.z)));
}

fn block(a: vec4f, b: vec4f, c: vec4f, d: vec4f) -> vec3f {
    let total = a + b + c + d;
    return total.rgb / total.w;
}

@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f {
    let offsets = array(vec2f(-1, 1), vec2f(1, 1), vec2f(-1, -1), vec2f(1, -1),
                        vec2f(-2, 2), vec2f(0, 2), vec2f(2, 2),
                        vec2f(-2, 0), vec2f(0, 0), vec2f(2, 0),
                        vec2f(-2, -2), vec2f(0, -2), vec2f(2, -2));
    let size = vec2i(textureDimensions(tex));
    var s: array<vec4f, 13>;
    for (var i = 0; i < 13; i++) {
        s[i] = weighted(sampleHDR(uv + offsets[i] / vec2f(size), size));
    }
    let center = block(s[0], s[1], s[2], s[3]);
    let outer = block(s[4], s[5], s[8], s[7]) + block(s[5], s[6], s[9], s[8])
              + block(s[7], s[8], s[11], s[10]) + block(s[8], s[9], s[12], s[11]);
    return vec4f(min(0.5 * center + 0.125 * outer, vec3f(65000)), 1);
}
