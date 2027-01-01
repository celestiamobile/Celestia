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

@group(0u) @binding(0u) var sourceTexture : texture_2d<f32>;

@group(0u) @binding(2u) var sourceSampler : sampler;

struct BloomParams {
  sceneSize : vec2<f32>,
  zeroBorder : f32,
  sceneScale : f32,
  radius : f32,
}

@group(0u) @binding(1u) var<uniform> params : BloomParams;

fn sampleRow(x: i32, y: i32, width: i32) -> vec3f {
    return textureLoad(sourceTexture, vec2i(clamp(x, 0, width - 1), y), 0).rgb;
}

@fragment fn main(@location(0) uv: vec2f) -> @location(0) vec4f {
    _ = sourceSampler;
    let size = vec2i(textureDimensions(sourceTexture));
    let position = uv * vec2f(size) - 0.5;
    let base = vec2i(floor(position));
    let phase = fract(position);
    let span = params.sceneSize / vec2f(size);
    let sigma = 0.75 * max(span.x, span.y) / span;
    var total = vec2f(0);
    var weights: array<vec2f, 8>;
    for (var i = 0; i < 8; i++) {
        let delta = (f32(i - 3) - phase) / sigma;
        let weight = exp(-0.5 * delta * delta);
        // Border taps still contribute to normalization, but not to color.
        total += weight;
        let pos = base + i - 3;
        let inside = (pos >= vec2i(0)) & (pos < size);
        weights[i] = select(vec2f(0), weight, inside | vec2<bool>(params.zeroBorder <= 0.5));
    }
    var color = vec3f(0);
    for (var j = 0; j < 8; j++) {
        let y = clamp(base.y + j - 3, 0, size.y - 1);
        let wy = weights[j].y;
        color += sampleRow(base.x - 3, y, size.x) * (weights[0].x * wy);
        color += sampleRow(base.x - 2, y, size.x) * (weights[1].x * wy);
        color += sampleRow(base.x - 1, y, size.x) * (weights[2].x * wy);
        color += sampleRow(base.x, y, size.x) * (weights[3].x * wy);
        color += sampleRow(base.x + 1, y, size.x) * (weights[4].x * wy);
        color += sampleRow(base.x + 2, y, size.x) * (weights[5].x * wy);
        color += sampleRow(base.x + 3, y, size.x) * (weights[6].x * wy);
        color += sampleRow(base.x + 4, y, size.x) * (weights[7].x * wy);
    }
    return vec4f(min(color / (total.x * total.y), vec3f(65000)) * params.radius, params.radius);
}
