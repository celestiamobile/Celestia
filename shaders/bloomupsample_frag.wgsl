struct BloomParams {
    sceneSize: vec2f,
    zeroBorder: f32,
}
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var<uniform> params: BloomParams;
@group(0) @binding(2) var linearSampler: sampler;

fn sampleColor(uv: vec2f, size: vec2f) -> vec3f {
    let color = textureSampleLevel(tex, linearSampler, uv, 0).rgb;
    if (params.zeroBorder > 0.5) {
        let edge = saturate(min(uv, 1.0 - uv) * size + 0.5);
        return color * edge.x * edge.y;
    }
    return color;
}

@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(tex));
    let span = params.sceneSize / size;
    let scale = max(span.x, span.y);
    var color = vec3f(0);
    if (coarse) {
        let pos = uv * size - 0.5;
        let sigma = 0.75 * scale / span;
        var weights: array<vec2f, 8>;
        var total = vec2f(0);
        for (var i = 0; i < 8; i++) {
            let delta = (f32(i - 3) - fract(pos)) / sigma;
            weights[i] = exp(-0.5 * delta * delta);
            total += weights[i];
        }
        for (var y = 0; y < 8; y++) {
            for (var x = 0; x < 8; x++) {
                let p = vec2i(floor(pos)) + vec2i(x - 3, y - 3);
                let q = clamp(p, vec2i(0), vec2i(size) - 1);
                if (params.zeroBorder <= 0.5 || all(p == q)) {
                    color += textureLoad(tex, q, 0).rgb * (weights[x].x * weights[y].y);
                }
            }
        }
        color /= total.x * total.y;
    } else {
        let ring = array(vec2f(0.923879533, 0.382683432), vec2f(0.382683432, 0.923879533),
                         vec2f(-0.382683432, 0.923879533), vec2f(-0.923879533, 0.382683432),
                         vec2f(-0.923879533, -0.382683432), vec2f(-0.382683432, -0.923879533),
                         vec2f(0.382683432, -0.923879533), vec2f(0.923879533, -0.382683432));
        color = sampleColor(uv, size) * 0.5;
        for (var i = 0; i < 8; i++) {
            color += sampleColor(uv + ring[i] * scale / params.sceneSize, size) * 0.0625;
        }
    }
    return vec4f(min(color, vec3f(65000)) * 0.5, 0.5);
}
