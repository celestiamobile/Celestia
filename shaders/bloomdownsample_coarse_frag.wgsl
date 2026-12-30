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

fn sampleColor(uv: vec2f, size: vec2f) -> vec3f {
    let edge = saturate(min(uv * size + 0.5, (1.0 - uv) * size + 0.5));
    return textureSampleLevel(sourceTexture, sourceSampler, uv, 0.0).rgb * (edge.x * edge.y);
}

fn row(center: vec2f, size: vec2f, y: f32, weight: f32, start: vec3f) -> vec3f {
    var color = start;
    color += sampleColor(center + vec2f(-2.0, y) / size, size) * (0.0625 * weight);
    color += sampleColor(center + vec2f(-1.0, y) / size, size) * (0.25 * weight);
    color += sampleColor(center + vec2f( 0.0, y) / size, size) * (0.375 * weight);
    color += sampleColor(center + vec2f( 1.0, y) / size, size) * (0.25 * weight);
    color += sampleColor(center + vec2f( 2.0, y) / size, size) * (0.0625 * weight);
    return color;
}

@fragment fn main(@location(0) uv: vec2f) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(sourceTexture));
    var color = row(uv, size, -2, 0.0625, vec3f(0));
    color = row(uv, size, -1, 0.25, color);
    color = row(uv, size, 0, 0.375, color);
    color = row(uv, size, 1, 0.25, color);
    color = row(uv, size, 2, 0.0625, color);
    return vec4f(min(color, vec3f(65000)), 1);
}
