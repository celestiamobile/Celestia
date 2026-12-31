// SPDX-License-Identifier: GPL-2.0-or-later

struct SurfacePsf {
    rect: vec4f,
    axis: vec2f,
    across: vec2f,
    radiance: vec3f,
    cosPhase: f32,
    depth: f32,
    radius: f32,
    extent: f32,
}
@group(0) @binding(1) var<uniform> disc: SurfacePsf;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex fn vs(@builtin(vertex_index) index: u32) -> Vertex {
    let uv = vec2f(f32(index & 1u), f32(index >> 1u));
    let xy = disc.rect.xy + uv * disc.rect.zw;
    return Vertex(vec4f(xy, max(0.0, sceneDepth(disc.depth, 1.0)), 1.0), uv);
}

const pi = 3.14159265;

fn core(p: vec2f) -> f32 {
    const sigma = 0.71122;
    let radius = disc.radius;
    let lo = max(-radius, p.y - 3.5 * sigma);
    let hi = min(radius, p.y + 3.5 * sigma);
    if lo >= hi || abs(p.x) > radius + 3.5 * sigma {
        return 0.0;
    }
    let stepY = (hi - lo) / 8.0;
    var sum = 0.0;
    for (var i = 0; i < 8; i++) {
        let y = lo + (f32(i) + 0.5) * stepY;
        let x = sqrt(max(0.0, radius * radius - y * y));
        let d = (vec2f(-disc.cosPhase, 1.0) * x - p.x) / sigma;
        let cdf = 1.0 / (1.0 + exp(-d * (1.5976 + 0.07056 * d * d)));
        let dy = (y - p.y) / sigma;
        sum += (cdf.y - cdf.x) * exp(-0.5 * dy * dy);
    }
    let gaussianNorm = inverseSqrt(2.0 * pi) / sigma;
    return sum * gaussianNorm * stepY / max(0.5 * (1.0 + disc.cosPhase), 1e-6);
}

@fragment fn fs(v: Vertex) -> SceneLight {
    let delta = (2.0 * v.uv - 1.0) * disc.extent;
    let p = vec2f(dot(delta, disc.axis), dot(delta, disc.across));
    let radius = disc.radius;
    let cosPhase = disc.cosPhase;
    let shift = 4.0 / (3.0 * pi) * (1.0 - cosPhase);
    var variance = vec2f((1.0 - cosPhase + cosPhase * cosPhase) * 0.25 - shift * shift, 0.25);
    variance = 9.0 + 1.0 / 12.0 + variance * radius * radius;
    let q = p - vec2f(shift * radius, 0.0);
    let wing = 0.5 * radius * radius * inverseSqrt(variance.x * variance.y) * exp(-0.5 * dot(q / variance, q));
    return SceneLight(vec4f(disc.radiance * mix(core(p), wing, 0.01), 0.0), vec4f(0));
}
