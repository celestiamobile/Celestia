struct PSF {
    radius: f32,
    a: f32,
    b: f32,
    padding: f32,
}
@group(0) @binding(0) var<uniform> params: PSF;

@fragment fn fs(@location(0) offset: vec2f,
                @location(1) @interpolate(flat) tint: vec4f,
                @location(2) @interpolate(flat) glow: vec4f) -> @location(0) vec4f {
    let px = length(offset);
    let cone = max(1.0 - px / params.radius, 0.0) * tint.w;
    let s = max((glow.x / max(px, 0.0001) - params.a) * params.b, 0.0);
    let halo = min(s * s * sqrt(s), glow.y) * glow.z;
    return vec4f(tint.rgb * (cone + halo), 1.0);
}
