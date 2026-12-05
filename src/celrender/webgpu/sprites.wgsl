// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct Parameters {
    clipFromView: mat4x4f,
    viewFromModel: mat4x4f,
    sprite: vec4f,
    cluster: vec4f,
    raster: vec4f,
}

@group(0) @binding(0) var<uniform> parameters: Parameters;
@group(0) @binding(1) var spriteTexture: texture_2d<f32>;
@group(0) @binding(2) var filtering: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}

@vertex
fn vs(@builtin(vertex_index) index: u32,
      @location(0) position: vec3f,
      @location(1) radius: f32,
      @location(2) color: vec4f,
      @location(3) density: f32) -> Vertex {
    let corners = array<vec2f, 6>(vec2f(0, 0), vec2f(1, 0), vec2f(0, 1),
                                  vec2f(0, 1), vec2f(1, 0), vec2f(1, 1));
    let uv = corners[index];
    let center = (parameters.viewFromModel * vec4f(position, 1)).xyz;
    var size = radius * parameters.sprite.x;
    var alpha = parameters.sprite.y;
    if parameters.cluster.y > 0.0 {
        size *= max(-center.z, 0.0) / parameters.cluster.z * parameters.cluster.w *
                min(length(center) / parameters.cluster.y, 1.0);
        size = max(size, 0.5 * parameters.sprite.z * max(-center.z, 0.0));
        alpha = min(1.0, alpha * (1.0 - parameters.cluster.x * density));
    }
    var result: Vertex;
    result.uv = uv;
    result.color = color;
    if parameters.cluster.y == 0.0 && parameters.sprite.z != 0.0 {
        let fraction = size / max(length(vec4f(center, parameters.sprite.w)), 1e-20);
        if fraction >= parameters.sprite.z {
            result.position = vec4f(0, 0, 0, 1);
            return result;
        }
        alpha *= max(parameters.sprite.z - fraction, 0.0);
    }
    let point = center + vec3f((uv * 2.0 - 1.0) * size, 0);
    let clip = parameters.clipFromView * vec4f(point, 1);
    result.position = vec4f(clip.xy, 0.5 * (clip.z + clip.w), clip.w);
    result.color.a *= alpha;
    if parameters.raster.x > 0 {
        var pixelClip = parameters.clipFromView * vec4f(center, 1);
        var pixelSize = size;
        if parameters.raster.z > 0 {
            let pixel = floor((pixelClip.xy / pixelClip.w * 0.5 + 0.5) * parameters.raster.xy) + 0.5;
            pixelClip.x = (pixel.x * 2.0 / parameters.raster.x - 1.0) * pixelClip.w;
            pixelClip.y = (pixel.y * 2.0 / parameters.raster.y - 1.0) * pixelClip.w;
            pixelSize = max(floor(size * 2.0 + 0.5), 1.0) * 0.5;
        }
        pixelClip = vec4f(pixelClip.xy + (uv * 2.0 - 1.0) * pixelSize *
                         2.0 / parameters.raster.xy * pixelClip.w, pixelClip.zw);
        result.position = vec4f(pixelClip.xy, 0.5 * (pixelClip.z + pixelClip.w), pixelClip.w);
    }
    return result;
}

@fragment
fn fs(vertex: Vertex) -> @location(0) vec4f {
    return vertex.color * textureSample(spriteTexture, filtering, vertex.uv);
}
