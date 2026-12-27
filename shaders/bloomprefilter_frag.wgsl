// Adapted from https://github.com/Froyok/Bloom
// MIT License
//
// Copyright (c) 2025 Léna Piquet
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

@group(0) @binding(0) var sourceTexture : texture_2d<f32>;
@group(0) @binding(2) var sourceSampler : sampler;

fn safeTexel(coord : vec2i, size : vec2i) -> vec3f {
    let color = textureLoad(sourceTexture, clamp(coord, vec2i(0), size - vec2i(1)), 0).rgb;
    if (any((bitcast<vec3u>(color) & vec3u(0x7fffffffu)) > vec3u(0x7f800000u))) {
        return vec3f(0.0);
    }
    return clamp(color, vec3f(0.0), vec3f(65504.0));
}

fn sampleColor(uv : vec2f, size : vec2i) -> vec3f {
    let color = textureSampleLevel(sourceTexture, sourceSampler, uv, 0.0).rgb;
    if (all((bitcast<vec3u>(color) & vec3u(0x7fffffffu)) < vec3u(0x7f800000u))) {
        return clamp(color, vec3f(0.0), vec3f(65504.0));
    }

    // Reconstruct non-finite samples from sanitized texels.
    let position = uv * vec2f(size) - 0.5;
    let base = vec2i(floor(position));
    let phase = fract(position);
    let top = mix(safeTexel(base, size), safeTexel(base + vec2i(1, 0), size), phase.x);
    let bottom = mix(safeTexel(base + vec2i(0, 1), size), safeTexel(base + vec2i(1), size), phase.x);
    return clamp(mix(top, bottom, phase.y), vec3f(0.0), vec3f(65504.0));
}

fn brightness(c : vec3f) -> f32 {
    return max(c.r, max(c.g, c.b));
}

fn averageBlock(a : vec3f, b : vec3f, c : vec3f, d : vec3f) -> vec3f {
    let w = 1.0 / (vec4f(brightness(a), brightness(b), brightness(c), brightness(d)) + 1.0);
    return (a * w.x + b * w.y + c * w.z + d * w.w) / dot(w, vec4f(1.0));
}

@fragment
fn main(@location(0) uv : vec2f) -> @location(0) vec4f {
    let size = vec2i(textureDimensions(sourceTexture, 0));
    let extent = vec2f(size);
    // Keep the taps static to avoid dynamically indexed arrays on mobile GPUs.
    let center = averageBlock(sampleColor(uv + vec2f(-1,  1) / extent, size),
                              sampleColor(uv + vec2f( 1,  1) / extent, size),
                              sampleColor(uv + vec2f(-1, -1) / extent, size),
                              sampleColor(uv + vec2f( 1, -1) / extent, size));
    let a = sampleColor(uv + vec2f(-2,  2) / extent, size);
    let b = sampleColor(uv + vec2f( 0,  2) / extent, size);
    let c = sampleColor(uv + vec2f( 2,  2) / extent, size);
    let d = sampleColor(uv + vec2f(-2,  0) / extent, size);
    let e = sampleColor(uv, size);
    let f = sampleColor(uv + vec2f( 2,  0) / extent, size);
    let g = sampleColor(uv + vec2f(-2, -2) / extent, size);
    let h = sampleColor(uv + vec2f( 0, -2) / extent, size);
    let i = sampleColor(uv + vec2f( 2, -2) / extent, size);
    let outer = averageBlock(a, b, e, d) + averageBlock(b, c, f, e)
              + averageBlock(d, e, h, g) + averageBlock(e, f, i, h);
    return vec4f(min(center * 0.5 + outer * 0.125, vec3f(65000.0)), 1.0);
}
