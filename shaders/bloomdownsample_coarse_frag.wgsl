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

var<private> fragColor : vec4<f32>;

fn main_inner(texCoord : vec2<f32>) {
  var size : vec2<i32>;
  var color : vec3<f32>;
  var y : i32;
  var x : i32;
  var param : vec2<f32>;
  var param_1 : vec2<i32>;
  _ = sourceSampler;
  size = vec2<i32>(textureDimensions(sourceTexture, 0i));
  color = vec3<f32>();
  y = -2i;
  loop {
    if ((y <= 2i)) {
      x = -2i;
      loop {
        if ((x <= 2i)) {
          param = (texCoord + (vec2<f32>(f32(x), f32(y)) / vec2<f32>(size)));
          param_1 = size;
          let v_1 = (v(&(param), &(param_1)) * (array<f32, 5u>(0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f)[(x + 2i)] * array<f32, 5u>(0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f)[(y + 2i)]));
          color = (color + v_1);
          continue;
        } else {
          break;
        }

        continuing {
          x = (x + 1i);
        }
      }
      continue;
    } else {
      break;
    }

    continuing {
      y = (y + 1i);
    }
  }
  let v_2 = min(color, vec3<f32>(65000.0f));
  fragColor = vec4<f32>(v_2.x, v_2.y, v_2.z, 1.0f);
}

fn v(uv : ptr<function, vec2<f32>>, size : ptr<function, vec2<i32>>) -> vec3<f32> {
  var color : vec3<f32>;
  var edge : vec2<f32>;
  color = textureSampleLevel(sourceTexture, sourceSampler, *(uv), 0.0f).xyz;
  edge = clamp(min(((*(uv) * vec2<f32>(*(size))) + vec2<f32>(0.5f)), (((vec2<f32>(1.0f) - *(uv)) * vec2<f32>(*(size))) + vec2<f32>(0.5f))), vec2<f32>(), vec2<f32>(1.0f));
  let v_3 = (edge.x * edge.y);
  color = (color * v_3);
  return color;
}

@fragment
fn main(@location(0u) texCoord : vec2<f32>) -> @location(0u) vec4<f32> {
  main_inner(texCoord);
  return fragColor;
}
