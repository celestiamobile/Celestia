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

struct BloomParams {
    sceneSize: vec2f,
    zeroBorder: f32,
    sceneScale: f32,
}

@group(0u) @binding(0u) var sourceTexture : texture_2d<f32>;
@group(0u) @binding(1u) var<uniform> params: BloomParams;
@group(0u) @binding(2u) var sourceSampler : sampler;

const offsets = array(
    vec2f(-1,  1), vec2f(1,  1),
    vec2f(-1, -1), vec2f(1, -1),
    vec2f(-2,  2), vec2f(0,  2), vec2f(2,  2),
    vec2f(-2,  0), vec2f(0,  0), vec2f(2,  0),
    vec2f(-2, -2), vec2f(0, -2), vec2f(2, -2)
);

fn magnitudeBits(value: vec3f) -> vec3u {
    return bitcast<vec3u>(value) & vec3u(0x7fffffffu);
}

fn safeTexel(coord: vec2i, size: vec2i) -> vec3f {
    let rgb = textureLoad(sourceTexture, clamp(coord, vec2i(0), size - 1), 0).rgb;
    if any(magnitudeBits(rgb) > vec3u(0x7f800000u)) {
        return vec3f(0);
    }
    return clamp(rgb, vec3f(0), vec3f(65504));
}

fn safeSample(uv: vec2f, size: vec2i) -> vec3f {
    let position = uv * vec2f(size) - 0.5;
    let base = vec2i(floor(position));
    let phase = fract(position);
    let lower = mix(safeTexel(base, size), safeTexel(base + vec2i(1, 0), size), phase.x);
    let upper = mix(safeTexel(base + vec2i(0, 1), size), safeTexel(base + vec2i(1), size), phase.x);
    return clamp(mix(lower, upper, phase.y), vec3f(0), vec3f(65504));
}

fn averageBlock(a: vec3f, b: vec3f, c: vec3f, d: vec3f) -> vec3f {
    let brightness = vec4f(max(a.r, max(a.g, a.b)), max(b.r, max(b.g, b.b)),
                           max(c.r, max(c.g, c.b)), max(d.r, max(d.g, d.b)));
    let w = 1.0 / (brightness + params.sceneScale);
    return (a * w.x + b * w.y + c * w.z + d * w.w) / dot(w, vec4f(1));
}

fn prefilter(s: array<vec3f, 13>) -> vec3f {
    return 0.5 * averageBlock(s[0], s[1], s[2], s[3])
         + 0.125 * (averageBlock(s[4], s[5], s[8], s[7])
                  + averageBlock(s[5], s[6], s[9], s[8])
                  + averageBlock(s[7], s[8], s[11], s[10])
                  + averageBlock(s[8], s[9], s[12], s[11]));
}

fn tap(uv: vec2f, size: vec2i, i: u32, peak: ptr<function, vec3u>) -> vec3f {
    let value = textureSampleLevel(sourceTexture, sourceSampler, uv + offsets[i] / vec2f(size), 0.0).rgb;
    *peak = max(*peak, magnitudeBits(value));
    return clamp(value, vec3f(0), vec3f(65504));
}

@fragment
fn main(@location(0) texCoord: vec2f) -> @location(0) vec4f {
    let size = vec2i(textureDimensions(sourceTexture, 0));
    var peak = vec3u(0);
    let samples = array(
        tap(texCoord, size, 0, &peak), tap(texCoord, size, 1, &peak),
        tap(texCoord, size, 2, &peak), tap(texCoord, size, 3, &peak),
        tap(texCoord, size, 4, &peak), tap(texCoord, size, 5, &peak), tap(texCoord, size, 6, &peak),
        tap(texCoord, size, 7, &peak), tap(texCoord, size, 8, &peak), tap(texCoord, size, 9, &peak),
        tap(texCoord, size, 10, &peak), tap(texCoord, size, 11, &peak), tap(texCoord, size, 12, &peak),
    );
    if all(peak == vec3u(0)) {
        return vec4f(0, 0, 0, 1);
    }
    var color = prefilter(samples);
    // Keep the fast path's samples out of the dynamically indexed repair loop.
    if any(peak >= vec3u(0x7f800000u)) {
        var repaired: array<vec3f, 13>;
        for (var i = 0; i < 13; i++) {
            let uv = texCoord + offsets[i] / vec2f(size);
            let value = textureSampleLevel(sourceTexture, sourceSampler, uv, 0.0).rgb;
            if any(magnitudeBits(value) >= vec3u(0x7f800000u)) {
                repaired[i] = safeSample(uv, size);
            } else {
                repaired[i] = clamp(value, vec3f(0), vec3f(65504));
            }
        }
        color = prefilter(repaired);
    }
    return vec4f(min(color, vec3f(65000)), 1);
}
