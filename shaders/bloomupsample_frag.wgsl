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

struct BloomParams {
    sceneSize: vec2f,
    zeroBorder: f32,
}

@group(0) @binding(1) var<uniform> params: BloomParams;

fn sampleColor(uv: vec2f, size: vec2f) -> vec3f {
    let color = textureSampleLevel(sourceTexture, sourceSampler, uv, 0.0).rgb;
    if params.zeroBorder > 0.5 {
        let edge = saturate(min(uv * size + 0.5, (1.0 - uv) * size + 0.5));
        return color * (edge.x * edge.y);
    }
    return color;
}

@fragment fn main(@location(0) uv: vec2f) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(sourceTexture));
    let pixelSpan = params.sceneSize / size;
    let stepSize = max(pixelSpan.x, pixelSpan.y) / params.sceneSize;
    // Match the rotated circular stencil in bloomupsample_frag.glsl.
    const a = 0.923879533f;
    const b = 0.382683432f;
    var color = sampleColor(uv, size) * 0.5;
    color += sampleColor(uv + vec2f( a,  b) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f( b,  a) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f(-b,  a) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f(-a,  b) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f(-a, -b) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f(-b, -a) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f( b, -a) * stepSize, size) * 0.0625;
    color += sampleColor(uv + vec2f( a, -b) * stepSize, size) * 0.0625;
    return vec4f(min(color, vec3f(65000)) * 0.5, 0.5);
}
