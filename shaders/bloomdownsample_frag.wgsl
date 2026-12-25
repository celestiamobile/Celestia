@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(2) var linearSampler: sampler;

@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(tex));
    let radius = select(1, 2, coarse);
    let weights = select(vec3f(0.5, 0.25, 0), vec3f(0.375, 0.25, 0.0625), coarse);
    var sum = vec3f(0);
    for (var y = -radius; y <= radius; y++) {
        for (var x = -radius; x <= radius; x++) {
            let p = uv + vec2f(f32(x), f32(y)) / size;
            let edge = saturate(min(p, 1.0 - p) * size + 0.5);
            let weight = weights[abs(x)] * weights[abs(y)];
            sum += textureSampleLevel(tex, linearSampler, p, 0).rgb * edge.x * edge.y * weight;
        }
    }
    return vec4f(min(sum, vec3f(65000)), 1);
}
