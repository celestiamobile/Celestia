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

@vertex
fn vs(@builtin(vertex_index) index: u32) -> ScreenVertex {
    let positions = array<vec2f, 3>(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    let position = positions[index];
    return ScreenVertex(vec4f(position, 0, 1), position * vec2f(0.5, -0.5) + vec2f(0.5));
}

fn coherentPixel(pixel: vec2i, depths: vec4f) -> bool {
    let offsets = depths.yzw - vec3f(depths.x);
    let changes = abs(dpdx(offsets)) + abs(dpdy(offsets));
    let covered = depths < vec4f(1);
    let uv = (vec2f(pixel) + vec2f(0.5)) / parameters.camera.zw;
    let viewRay = vec3f((uv * vec2f(2, -2) + vec2f(-1, 1)) * parameters.camera.xy, -1);
    let eye = (parameters.atmosphere.atmosphereFromView * vec4f(0, 0, 0, 1)).xyz;
    let ray = (parameters.atmosphere.atmosphereFromView * vec4f(viewRay, 0)).xyz;
    let impact = cross(eye, ray);
    let radii = parameters.atmosphere.radiusScaleHeights.xy;
    let discriminants = radii * radii * dot(ray, ray) - vec2f(dot(impact, impact));
    let footprint = abs(dpdx(discriminants)) + abs(dpdy(discriminants));
    // Keep sample shading at geometric silhouettes and depth discontinuities.
    return all(abs(discriminants) > footprint * 2.0) &&
           (all(covered) || !any(covered)) && all(changes <= vec3f(2e-7));
}

fn scatter(vertex: ScreenVertex, depth: f32) -> ScatteringResult {
    let uv = vertex.uv;
    let viewRay = normalize(vec3f((uv * vec2f(2, -2) + vec2f(-1, 1)) * parameters.camera.xy, -1));
    let eye = (parameters.atmosphere.atmosphereFromView * vec4f(0, 0, 0, 1)).xyz;
    let ray = (parameters.atmosphere.atmosphereFromView * vec4f(viewRay, 0)).xyz;
    let outer = parameters.atmosphere.radiusScaleHeights.x;
    var distance = (length(eye) + outer * 2.0) / length(ray);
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
