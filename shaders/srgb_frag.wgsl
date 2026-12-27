struct Display {
    exposure: f32,
    bloomStrength: f32,
    curve: u32,
    flags: u32,
}
@group(0) @binding(0) var scene: texture_2d<f32>;
@group(0) @binding(1) var<uniform> params: Display;
@group(0) @binding(2) var bloom: texture_2d<f32>;
@group(0) @binding(3) var sceneSampler: sampler;
@group(0) @binding(4) var bloomSampler: sampler;

@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f {
    let pixel = textureSampleLevel(scene, sceneSampler, uv, 0.0);
    let nan = (bitcast<vec3u>(pixel.rgb) & vec3u(0x7fffffffu)) > vec3u(0x7f800000u);
    let clean = select(clamp(pixel.rgb, vec3f(0), vec3f(65504)), vec3f(0), nan);
    var rgb = clean;
    if params.bloomStrength > 0 {
        let halo = textureSampleLevel(bloom, bloomSampler, uv, 0.0).rgb;
        rgb = mix(clean, halo, params.bloomStrength);
    }
    let x = params.exposure * clamp(rgb, vec3f(0), vec3f(65504));
    switch params.curve {
        case 1u: { rgb = 1.0 - exp(-x); }
        case 2u: { rgb = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14); }
        case 3u: { rgb = x / (1.0 + x); }
        default: {}
    }
    rgb = saturate(rgb);
    var encoded = rgb;
    if (params.flags & 2u) == 0u {
        encoded = select(12.92 * rgb, 1.055 * pow(rgb, vec3f(1.0 / 2.4)) - 0.055, rgb >= vec3f(0.0031308));
    }
    let alpha = max(pixel.a, max(encoded.r, max(encoded.g, encoded.b)));
    return vec4f(encoded, select(pixel.a, alpha, (params.flags & 1u) != 0u));
}
