// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct AtmosphereUniforms {
    atmosphere: ScatteringParameters,
    camera: vec4f,
    component: vec4u,
}

@group(0) @binding(0) var<uniform> parameters: AtmosphereUniforms;
@group(0) @binding(2) var<storage, read> intervals: array<vec4f>;
@group(0) @binding(3) var ringTexture: texture_2d_array<f32>;
@group(0) @binding(4) var ringFiltering: sampler;

struct ScreenVertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(linear, sample) uv: vec2f,
}

@vertex
fn vs(@builtin(vertex_index) index: u32) -> ScreenVertex {
    let positions = array<vec2f, 3>(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    let position = positions[index];
    return ScreenVertex(vec4f(position, 0, 1), position * vec2f(0.5, -0.5) + vec2f(0.5));
}

fn scatter(vertex: ScreenVertex, sample: u32) -> ScatteringResult {
    let pixel = vertex.position;
    let uv = vertex.uv;
    let viewRay = normalize(vec3f((uv * vec2f(2, -2) + vec2f(-1, 1)) * parameters.camera.xy, -1));
    let eye = (parameters.atmosphere.atmosphereFromView * vec4f(0, 0, 0, 1)).xyz;
    let ray = (parameters.atmosphere.atmosphereFromView * vec4f(viewRay, 0)).xyz;
    let outer = parameters.atmosphere.radiusScaleHeights.x;
    var distance = (length(eye) + outer * 2.0) / length(ray);
    let depth = loadDepth(vec2i(pixel.xy), sample);
    if depth < 1.0 {
        for (var i = 0u; i < arrayLength(&intervals); i++) {
            let interval = intervals[i];
            if depth >= interval.z && depth <= interval.w {
                let localDepth = clamp((depth - interval.z) / (interval.w - interval.z), 0.0, 1.0);
                let zDistance = interval.x / (1.0 - localDepth * (1.0 - interval.x / interval.y));
                distance = min(distance, zDistance / (-viewRay.z));
                break;
            }
        }
    }
    return integrateAtmosphere(eye, eye + ray * distance, ringTexture, ringFiltering);
}
