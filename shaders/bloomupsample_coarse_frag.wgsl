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
  var position : vec2<f32>;
  var base : vec2<f32>;
  var phase : vec2<f32>;
  var pixelSpan : vec2<f32>;
  var sigma : vec2<f32>;
  var total : vec2<f32>;
  var i : i32;
  var delta : vec2<f32>;
  var weights : array<vec2<f32>, 8u>;
  var color : vec3<f32>;
  var y : i32;
  var x : i32;
  var coord : vec2<i32>;
  _ = sourceSampler;
  size = vec2<f32>(vec2<i32>(textureDimensions(sourceTexture, 0i)));
  position = ((texCoord * size) - vec2<f32>(0.5f));
  base = floor(position);
  phase = (position - base);
  pixelSpan = (v.sceneSize / size);
  let v_1 = (0.75f * max(pixelSpan.x, pixelSpan.y));
  sigma = (vec2<f32>(v_1, v_1) / pixelSpan);
  total = vec2<f32>();
  i = 0i;
  loop {
    if ((i < 8i)) {
      let v_2 = f32((i - 3i));
      delta = ((vec2<f32>(v_2, v_2) - phase) / sigma);
      let v_3 = i;
      weights[v_3] = exp(((delta * -0.5f) * delta));
      let v_4 = weights[i];
      total = (total + v_4);
      continue;
    } else {
      break;
    }

    continuing {
      i = (i + 1i);
    }
  }
  color = vec3<f32>();
  y = 0i;
  loop {
    if ((y < 8i)) {
      x = 0i;
      loop {
        if ((x < 8i)) {
          coord = (vec2<i32>(base) + vec2<i32>((x - 3i), (y - 3i)));
          let v_5 = (v.zeroBorder <= 0.5f);
          var v_6 : bool;
          if (!(v_5)) {
            let v_7 = all((coord >= vec2<i32>()));
            var v_8 : bool;
            if (v_7) {
              v_8 = all((coord < vec2<i32>(size)));
            } else {
              v_8 = v_7;
            }
            v_6 = v_8;
          } else {
            v_6 = v_5;
          }
          if (v_6) {
            _ = sourceSampler;
            let v_9 = (textureLoad(sourceTexture, clamp(coord, vec2<i32>(), (vec2<i32>(size) - vec2<i32>(1i))), 0i).xyz * (weights[x].x * weights[y].y));
            color = (color + v_9);
          }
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
  let v_10 = (total.x * total.y);
  color = (color / vec3<f32>(v_10, v_10, v_10));
  let v_11 = (min(color, vec3<f32>(65000.0f)) * 0.5f);
  fragColor = vec4<f32>(v_11.x, v_11.y, v_11.z, 0.5f);
}

@fragment
fn main(@location(0u) texCoord : vec2<f32>) -> @location(0u) vec4<f32> {
  main_inner(texCoord);
  return fragColor;
}
