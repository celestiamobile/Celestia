// SPDX-License-Identifier: GPL-2.0-or-later
struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
    @location(2) @interpolate(flat) borderAxes: vec2f,
}

@vertex fn vs(@location(0) p: vec4f, @location(2) uv: vec4f, @location(8) color: vec4f) -> Vertex {
    return Vertex(vec4f(p.xy, 0.5 * (p.z + p.w), p.w), uv.xy, color, uv.zw);
}

fn coverage(distance: vec2f) -> f32 {
    let edge = clamp(distance + 0.5, vec2f(0), vec2f(1));
    return edge.x * edge.y;
}

fn borderMip(tex: texture_2d<f32>, s: sampler, uv: vec2f, axes: vec2<bool>, border: vec4f, lod: f32) -> vec4f {
    let edge = select(vec2f(1), min(uv, 1.0 - uv), axes);
    let lo = u32(lod);
    let hi = u32(ceil(lod));
    let a = coverage(edge * vec2f(textureDimensions(tex, lo)));
    let first = mix(border, textureSampleLevel(tex, s, uv, f32(lo)), a);
    if lo == hi { return first; }
    let b = coverage(edge * vec2f(textureDimensions(tex, hi)));
    return mix(first, mix(border, textureSampleLevel(tex, s, uv, f32(hi)), b), fract(lod));
}

fn borderSample(tex: texture_2d<f32>, s: sampler, input: Vertex) -> vec4f {
    let uv = input.uv;
    let size = vec2f(textureDimensions(tex));
    let p = uv * size;
    let dx = dpdx(p);
    let dy = dpdy(p);
    let footprint = max(length(dx), length(dy));
    let sampleColor = textureSample(tex, s, uv);
    let border = vec4f(0, 0, 0, input.color.z);
    let linear = select(input.color.x, input.color.y, footprint > 1.0);
    let axes = input.borderAxes > vec2f(0.5);
    let edge = select(vec2f(1), min(uv, 1.0 - uv), axes);
    if linear < 0.5 {
        let inside = select(vec2f(0), uv, axes);
        return select(border, sampleColor, all(inside >= vec2f(0)) && all(inside < vec2f(1)));
    }
    let last = f32(textureNumLevels(tex) - 1u);
    if input.color.w < 0.5 || footprint <= 1.0 {
        return mix(border, sampleColor, coverage(edge * size));
    }
    // Use native filtering in the interior. At the border, weight each tap
    // separately so out-of-bounds samples don't replicate the edge color.
    let minor = max(1.0, min(length(dx), length(dy)));
    let taps = min(round(input.color.w) - 1.0, ceil(footprint / minor));
    if taps > 1.0 {
        let major = select(dy, dx, length(dx) >= length(dy));
        let width = max(minor, footprint / taps);
        if all(!axes | (edge * size >= abs(major) * 0.5 + width)) { return sampleColor; }
        let lod = min(log2(width), last);
        var sum = vec4f(0);
        for (var i = 0u; i < u32(taps); i++) {
            let offset = ((f32(i) + 0.5) / taps - 0.5) * major / size;
            sum += borderMip(tex, s, uv + offset, axes, border, lod);
        }
        return sum / taps;
    }
    // Weight each mip's edge texels before trilinear interpolation.
    let level = min(log2(footprint), last);
    let lod = select(round(level), level, input.color.w > 1.5);
    if all(edge * vec2f(textureDimensions(tex, u32(ceil(lod)))) >= vec2f(0.5)) { return sampleColor; }
    return borderMip(tex, s, uv, axes, border, lod);
}
