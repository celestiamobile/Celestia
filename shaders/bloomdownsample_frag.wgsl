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
    let color = textureSampleLevel(sourceTexture, sourceSampler, uv, 0.0).rgb;
    let edge = clamp(min(uv * size + 0.5, (1.0 - uv) * size + 0.5), vec2f(0), vec2f(1));
    return color * (edge.x * edge.y);
}

@fragment
fn main(@location(0) texCoord: vec2f) -> @location(0) vec4f {
    let dimensions = textureDimensions(sourceTexture, 0);
    let size = vec2f(dimensions);
    var color = vec3f(0);
    // At exact 2:1 the effective weights are [1,3,3,1]/8 per axis.
    if all(dimensions % 2u == vec2u(0)) {
        let d = 0.75 / size;
        let e = vec2f(d.x, -d.y);
        color = 0.25 * (sampleColor(texCoord + d, size) + sampleColor(texCoord - d, size)
                      + sampleColor(texCoord + e, size) + sampleColor(texCoord - e, size));
    } else {
        for (var y = -1; y <= 1; y++) {
            for (var x = -1; x <= 1; x++) {
                let weight = select(1, 2, x == 0) * select(1, 2, y == 0);
                color += sampleColor(texCoord + vec2f(vec2i(x, y)) / size, size) * f32(weight) / 16.0;
            }
        }
    }
    return vec4f(min(color, vec3f(65000)), 1);
}
