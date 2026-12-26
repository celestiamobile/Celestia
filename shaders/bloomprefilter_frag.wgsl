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
  var overflow : i32;
  var i : i32;
  var value : vec3<f32>;
  var samples : array<vec3<f32>, 13u>;
  var i_1 : i32;
  var param : vec2<f32>;
  var param_1 : vec2<i32>;
  var color : vec3<f32>;
  var param_2 : vec3<f32>;
  var param_3 : vec3<f32>;
  var param_4 : vec3<f32>;
  var param_5 : vec3<f32>;
  var param_6 : vec3<f32>;
  var param_7 : vec3<f32>;
  var param_8 : vec3<f32>;
  var param_9 : vec3<f32>;
  var param_10 : vec3<f32>;
  var param_11 : vec3<f32>;
  var param_12 : vec3<f32>;
  var param_13 : vec3<f32>;
  var param_14 : vec3<f32>;
  var param_15 : vec3<f32>;
  var param_16 : vec3<f32>;
  var param_17 : vec3<f32>;
  var param_18 : vec3<f32>;
  var param_19 : vec3<f32>;
  var param_20 : vec3<f32>;
  var param_21 : vec3<f32>;
  _ = sourceSampler;
  size = vec2<i32>(textureDimensions(sourceTexture, 0i));
  overflow = 0i;
  i = 0i;
  loop {
    if ((i < 13i)) {
      value = textureSampleLevel(sourceTexture, sourceSampler, (texCoord + (array<vec2<f32>, 13u>(vec2<f32>(-1.0f, 1.0f), vec2<f32>(1.0f), vec2<f32>(-1.0f), vec2<f32>(1.0f, -1.0f), vec2<f32>(-2.0f, 2.0f), vec2<f32>(0.0f, 2.0f), vec2<f32>(2.0f), vec2<f32>(-2.0f, 0.0f), vec2<f32>(), vec2<f32>(2.0f, 0.0f), vec2<f32>(-2.0f), vec2<f32>(0.0f, -2.0f), vec2<f32>(2.0f, -2.0f))[i] / vec2<f32>(size))), 0.0f).xyz;
      let v = any(((bitcast<vec3<u32>>(value) & vec3<u32>(2147483647u)) > vec3<u32>(2139095040u)));
      var v_1 : bool;
      if (!(v)) {
        v_1 = any(((bitcast<vec3<u32>>(value) & vec3<u32>(2147483647u)) == vec3<u32>(2139095040u)));
      } else {
        v_1 = v;
      }
      if (v_1) {
        let v_2 = (1i << bitcast<u32>(i));
        overflow = (overflow | v_2);
      }
      let v_3 = i;
      samples[v_3] = clamp(value, vec3<f32>(), vec3<f32>(65504.0f));
      continue;
    } else {
      break;
    }

    continuing {
      i = (i + 1i);
    }
  }
  if ((overflow != 0i)) {
    i_1 = 0i;
    loop {
      if ((i_1 < 13i)) {
        if (((overflow & (1i << bitcast<u32>(i_1))) != 0i)) {
          let v_4 = i_1;
          param = (texCoord + (array<vec2<f32>, 13u>(vec2<f32>(-1.0f, 1.0f), vec2<f32>(1.0f), vec2<f32>(-1.0f), vec2<f32>(1.0f, -1.0f), vec2<f32>(-2.0f, 2.0f), vec2<f32>(0.0f, 2.0f), vec2<f32>(2.0f), vec2<f32>(-2.0f, 0.0f), vec2<f32>(), vec2<f32>(2.0f, 0.0f), vec2<f32>(-2.0f), vec2<f32>(0.0f, -2.0f), vec2<f32>(2.0f, -2.0f))[i_1] / vec2<f32>(size)));
          param_1 = size;
          samples[v_4] = v_5(&(param), &(param_1));
        }
        continue;
      } else {
        break;
      }

      continuing {
        i_1 = (i_1 + 1i);
      }
    }
  }
  param_2 = samples[0i];
  param_3 = samples[1i];
  param_4 = samples[2i];
  param_5 = samples[3i];
  color = (v_6(&(param_2), &(param_3), &(param_4), &(param_5)) * 0.5f);
  param_6 = samples[4i];
  param_7 = samples[5i];
  param_8 = samples[8i];
  param_9 = samples[7i];
  let v_7 = v_6(&(param_6), &(param_7), &(param_8), &(param_9));
  param_10 = samples[5i];
  param_11 = samples[6i];
  param_12 = samples[9i];
  param_13 = samples[8i];
  let v_8 = (v_7 + v_6(&(param_10), &(param_11), &(param_12), &(param_13)));
  param_14 = samples[7i];
  param_15 = samples[8i];
  param_16 = samples[11i];
  param_17 = samples[10i];
  let v_9 = (v_8 + v_6(&(param_14), &(param_15), &(param_16), &(param_17)));
  param_18 = samples[8i];
  param_19 = samples[9i];
  param_20 = samples[12i];
  param_21 = samples[11i];
  let v_10 = ((v_9 + v_6(&(param_18), &(param_19), &(param_20), &(param_21))) * 0.125f);
  color = (color + v_10);
  let v_11 = min(color, vec3<f32>(65000.0f));
  fragColor = vec4<f32>(v_11.x, v_11.y, v_11.z, 1.0f);
}

fn v_12(coord : ptr<function, vec2<i32>>, size : ptr<function, vec2<i32>>) -> vec3<f32> {
  var color : vec3<f32>;
  _ = sourceSampler;
  color = textureLoad(sourceTexture, clamp(*(coord), vec2<i32>(), (*(size) - vec2<i32>(1i))), 0i).xyz;
  if (any(((bitcast<vec3<u32>>(color) & vec3<u32>(2147483647u)) > vec3<u32>(2139095040u)))) {
    return vec3<f32>();
  }
  return clamp(color, vec3<f32>(), vec3<f32>(65504.0f));
}

fn v_5(uv : ptr<function, vec2<f32>>, size : ptr<function, vec2<i32>>) -> vec3<f32> {
  var position : vec2<f32>;
  var base : vec2<i32>;
  var phase : vec2<f32>;
  var color : vec3<f32>;
  var param : vec2<i32>;
  var param_22 : vec2<i32>;
  var param_23 : vec2<i32>;
  var param_24 : vec2<i32>;
  var param_25 : vec2<i32>;
  var param_26 : vec2<i32>;
  var param_27 : vec2<i32>;
  var param_28 : vec2<i32>;
  position = ((*(uv) * vec2<f32>(*(size))) - vec2<f32>(0.5f));
  base = vec2<i32>(floor(position));
  phase = fract(position);
  param = base;
  param_22 = *(size);
  let v_13 = v_12(&(param), &(param_22));
  param_23 = (base + vec2<i32>(1i, 0i));
  param_24 = *(size);
  let v_14 = v_12(&(param_23), &(param_24));
  let v_15 = phase.x;
  let v_16 = mix(v_13, v_14, vec3<f32>(v_15, v_15, v_15));
  param_25 = (base + vec2<i32>(0i, 1i));
  param_26 = *(size);
  let v_17 = v_12(&(param_25), &(param_26));
  param_27 = (base + vec2<i32>(1i));
  param_28 = *(size);
  let v_18 = v_12(&(param_27), &(param_28));
  let v_19 = phase.x;
  let v_20 = mix(v_17, v_18, vec3<f32>(v_19, v_19, v_19));
  let v_21 = phase.y;
  color = mix(v_16, v_20, vec3<f32>(v_21, v_21, v_21));
  return clamp(color, vec3<f32>(), vec3<f32>(65504.0f));
}

fn v_6(a : ptr<function, vec3<f32>>, b : ptr<function, vec3<f32>>, c : ptr<function, vec3<f32>>, d : ptr<function, vec3<f32>>) -> vec3<f32> {
  var brightness : vec4<f32>;
  var w : vec4<f32>;
  brightness = vec4<f32>(max((*(a)).x, max((*(a)).y, (*(a)).z)), max((*(b)).x, max((*(b)).y, (*(b)).z)), max((*(c)).x, max((*(c)).y, (*(c)).z)), max((*(d)).x, max((*(d)).y, (*(d)).z)));
  w = (vec4<f32>(1.0f) / (brightness + vec4<f32>(1.0f)));
  let v_22 = ((((*(a) * w.x) + (*(b) * w.y)) + (*(c) * w.z)) + (*(d) * w.w));
  let v_23 = dot(w, vec4<f32>(1.0f));
  return (v_22 / vec3<f32>(v_23, v_23, v_23));
}

@fragment
fn main(@location(0u) texCoord : vec2<f32>) -> @location(0u) vec4<f32> {
  main_inner(texCoord);
  return fragColor;
}
