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

@group(0) @binding(0) var sourceTexture: texture_2d<f32>;
@group(0) @binding(2) var sourceSampler: sampler;

const offsets = array(
    vec2f(-1,  1), vec2f(1,  1), vec2f(-1, -1), vec2f(1, -1),
    vec2f(-2,  2), vec2f(0,  2), vec2f(2,  2),
    vec2f(-2,  0), vec2f(0,  0), vec2f(2,  0),
    vec2f(-2, -2), vec2f(0, -2), vec2f(2, -2),
);

fn safeTexel(coord: vec2i, size: vec2i) -> vec3f {
    let color = textureLoad(sourceTexture, clamp(coord, vec2i(0), size - 1), 0).rgb;
    if any((bitcast<vec3u>(color) & vec3u(0x7fffffffu)) > vec3u(0x7f800000u)) {
        return vec3f(0);
    }
    return clamp(color, vec3f(0), vec3f(65504));
}

fn safeSample(uv: vec2f, size: vec2i) -> vec3f {
    let position = uv * vec2f(size) - 0.5;
    let base = vec2i(floor(position));
    let phase = fract(position);
    let color = mix(mix(safeTexel(base, size), safeTexel(base + vec2i(1, 0), size), phase.x),
                    mix(safeTexel(base + vec2i(0, 1), size), safeTexel(base + vec2i(1, 1), size), phase.x),
                    phase.y);
    return clamp(color, vec3f(0), vec3f(65504));
}

fn tap(uv: vec2f, size: vec2i, i: u32, overflow: ptr<function, u32>) -> vec3f {
    let color = textureSampleLevel(sourceTexture, sourceSampler, uv + offsets[i] / vec2f(size), 0.0).rgb;
    if any((bitcast<vec3u>(color) & vec3u(0x7fffffffu)) >= vec3u(0x7f800000u)) {
        *overflow |= 1u << i;
    }
    return clamp(color, vec3f(0), vec3f(65504));
}

fn brightness(c: vec3f) -> f32 {
    return max(c.r, max(c.g, c.b));
}

fn averageBlock(a: vec3f, b: vec3f, c: vec3f, d: vec3f) -> vec3f {
    let w = 1.0 / (vec4f(brightness(a), brightness(b), brightness(c), brightness(d)) + 1.0);
    return (a * w.x + b * w.y + c * w.z + d * w.w) / dot(w, vec4f(1));
}

@fragment fn main(@location(0) uv: vec2f) -> @location(0) vec4f {
    let size = vec2i(textureDimensions(sourceTexture));
    var overflow = 0u;
    // Use constant tap indices on the common path. Only refilter non-finite samples.
    var s = array(
        tap(uv, size, 0, &overflow), tap(uv, size, 1, &overflow),
        tap(uv, size, 2, &overflow), tap(uv, size, 3, &overflow),
        tap(uv, size, 4, &overflow), tap(uv, size, 5, &overflow), tap(uv, size, 6, &overflow),
        tap(uv, size, 7, &overflow), tap(uv, size, 8, &overflow), tap(uv, size, 9, &overflow),
        tap(uv, size, 10, &overflow), tap(uv, size, 11, &overflow), tap(uv, size, 12, &overflow),
    );
    if overflow != 0u {
        for (var i = 0u; i < 13u; i++) {
            if (overflow & (1u << i)) != 0u {
                s[i] = safeSample(uv + offsets[i] / vec2f(size), size);
            }
        }
    }
    let color = 0.5 * averageBlock(s[0], s[1], s[2], s[3])
              + 0.125 * (averageBlock(s[4], s[5], s[8], s[7])
                       + averageBlock(s[5], s[6], s[9], s[8])
                       + averageBlock(s[7], s[8], s[11], s[10])
                       + averageBlock(s[8], s[9], s[12], s[11]));
    return vec4f(min(color, vec3f(65000)), 1);
}
