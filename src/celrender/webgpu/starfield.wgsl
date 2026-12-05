// Copyright (C) 2026-present, the Celestia Development Team
// Original rendering algorithm by Askaniy Anpilogov
// (https://github.com/Askaniy/CelestiaStarRenderer).
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct Parameters {
    clipFromWorld: mat4x4f,
    viewport: vec2f,
    pointRadius: f32,
    pointScale: f32,
    psfA: f32,
    psfB: f32,
    minimumRadiance: f32,
    shellRadius: f32,
}

@group(0) @binding(0) var<uniform> parameters: Parameters;
override glow: bool = false;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) offset: vec2f,
    @location(1) @interpolate(flat) color: vec3f,
    @location(2) @interpolate(flat) peak: f32,
    @location(3) @interpolate(flat) alpha: f32,
    @location(4) @interpolate(flat) radius: f32,
    @location(5) @interpolate(flat) p04: f32,
    @location(6) @interpolate(flat) limbRadius: f32,
    @location(7) @interpolate(flat) limbValue: f32,
    @location(8) @interpolate(flat) alphaFade: f32,
}

@vertex
fn vs(@builtin(vertex_index) vertexIndex: u32,
      @location(0) position: vec3f,
      @location(1) peak: f32,
      @location(2) color: vec3f,
      @location(3) alpha: f32,
      @location(4) limbRadius: f32) -> Vertex {
    let corners = array<vec2f, 6>(
        vec2f(-1, -1), vec2f(1, -1), vec2f(-1, 1),
        vec2f(-1, 1), vec2f(1, -1), vec2f(1, 1));
    var radius = parameters.pointRadius;
    let p04 = pow(peak, 0.4);
    var limbValue = 0.0;
    var fadeExponent = 10.0;
    if glow {
        let fullRadius = p04 / parameters.psfA;
        let threshold = parameters.minimumRadiance / max(alpha, 1e-3);
        radius = min(p04 / (parameters.psfA + pow(threshold, 0.4) / parameters.psfB),
                     fullRadius);
        if limbRadius > 0 {
            let s = max(p04 / limbRadius - parameters.psfA, 0.0) * parameters.psfB;
            limbValue = min(s * s * sqrt(s), peak);
            if limbValue > 0 {
                fadeExponent = 1.0 + log2(peak / limbValue);
            }
        }
    }

    var worldPosition = position;
    if parameters.shellRadius > 0.0 {
        worldPosition *= parameters.shellRadius * inverseSqrt(max(dot(position, position), 1e-20));
    }
    var clip = parameters.clipFromWorld * vec4f(worldPosition, 1);
    clip.z = 0.5 * (clip.z + clip.w);
    clip = vec4f(clip.xy + corners[vertexIndex] * radius * parameters.pointScale *
                 2.0 / parameters.viewport * clip.w, clip.zw);

    var result: Vertex;
    result.position = clip;
    result.offset = corners[vertexIndex] * radius;
    result.color = color;
    result.peak = peak;
    result.alpha = alpha;
    result.radius = radius;
    result.p04 = p04;
    result.limbRadius = limbRadius;
    result.limbValue = limbValue;
    result.alphaFade = pow(alpha, fadeExponent);
    return result;
}

@fragment
fn fs(vertex: Vertex) -> @location(0) vec4f {
    let px = length(vertex.offset);
    var brightness = clamp(1.0 - px / parameters.pointRadius, 0.0, 1.0) * vertex.peak;
    if glow {
        if px >= vertex.radius {
            discard;
        }
        let s = max(vertex.p04 / max(px, 1e-6) - parameters.psfA, 0.0) * parameters.psfB;
        brightness = min(s * s * sqrt(s), vertex.peak) * vertex.alpha;
        if vertex.limbRadius > 0 && px < vertex.limbRadius && vertex.peak > 1 {
            let t = pow(1.0 - px / vertex.limbRadius, 0.125);
            let plateau = mix(vertex.limbValue, vertex.peak, t);
            brightness = max(plateau * vertex.alphaFade, vertex.limbValue * vertex.alpha);
        }
    }
    return vec4f(vertex.color * brightness, 0);
}
