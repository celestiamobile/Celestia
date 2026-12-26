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
}

@group(0u) @binding(1u) var<uniform> v : BloomParams;

var<private> fragColor : vec4<f32>;

fn main_inner(texCoord : vec2<f32>) {
  var size : vec2<f32>;
  var pixelSpan : vec2<f32>;
  var stepSize : vec2<f32>;
  var color : vec3<f32>;
  var param : vec2<f32>;
  var param_1 : vec2<f32>;
  var i : i32;
  var param_2 : vec2<f32>;
  var param_3 : vec2<f32>;
  _ = sourceSampler;
  size = vec2<f32>(vec2<i32>(textureDimensions(sourceTexture, 0i)));
  pixelSpan = (v.sceneSize / size);
  let v_1 = max(pixelSpan.x, pixelSpan.y);
  stepSize = (vec2<f32>(v_1, v_1) / v.sceneSize);
  param = texCoord;
  param_1 = size;
  color = (v_2(&(param), &(param_1)) * 0.5f);
  i = 0i;
  loop {
    if ((i < 8i)) {
      param_2 = (texCoord + (array<vec2<f32>, 8u>(vec2<f32>(0.92387950420379638672f, 0.3826834261417388916f), vec2<f32>(0.3826834261417388916f, 0.92387950420379638672f), vec2<f32>(-0.3826834261417388916f, 0.92387950420379638672f), vec2<f32>(-0.92387950420379638672f, 0.3826834261417388916f), vec2<f32>(-0.92387950420379638672f, -0.3826834261417388916f), vec2<f32>(-0.3826834261417388916f, -0.92387950420379638672f), vec2<f32>(0.3826834261417388916f, -0.92387950420379638672f), vec2<f32>(0.92387950420379638672f, -0.3826834261417388916f))[i] * stepSize));
      param_3 = size;
      let v_3 = (v_2(&(param_2), &(param_3)) * 0.0625f);
      color = (color + v_3);
      continue;
    } else {
      break;
    }

    continuing {
      i = (i + 1i);
    }
  }
  let v_4 = (min(color, vec3<f32>(65000.0f)) * 0.5f);
  fragColor = vec4<f32>(v_4.x, v_4.y, v_4.z, 0.5f);
}

fn v_2(uv : ptr<function, vec2<f32>>, size : ptr<function, vec2<f32>>) -> vec3<f32> {
  var color : vec3<f32>;
  var edge : vec2<f32>;
  color = textureSampleLevel(sourceTexture, sourceSampler, *(uv), 0.0f).xyz;
  if ((v.zeroBorder > 0.5f)) {
    edge = clamp(min(((*(uv) * *(size)) + vec2<f32>(0.5f)), (((vec2<f32>(1.0f) - *(uv)) * *(size)) + vec2<f32>(0.5f))), vec2<f32>(), vec2<f32>(1.0f));
    let v_5 = (edge.x * edge.y);
    color = (color * v_5);
  }
  return color;
}

@fragment
fn main(@location(0u) texCoord : vec2<f32>) -> @location(0u) vec4<f32> {
  main_inner(texCoord);
  return fragColor;
}
