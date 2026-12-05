// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct Parameters {
    clipFromWorld: mat4x4f,
    viewport: vec2f,
    width: f32,
    padding: f32,
}

@group(0) @binding(0) var<uniform> parameters: Parameters;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) color: vec4f,
    @location(1) @interpolate(linear) distance: f32,
}

@vertex
fn vs(@builtin(vertex_index) index: u32,
      @location(0) start: vec3f,
      @location(1) end: vec3f,
      @location(2) color: vec4f,
      @location(3) opacity: vec2f) -> Vertex {
    let corners = array<vec2f, 6>(vec2f(0, -1), vec2f(0, 1), vec2f(1, -1),
                                  vec2f(1, -1), vec2f(0, 1), vec2f(1, 1));
    var a = parameters.clipFromWorld * vec4f(start, 1);
    var b = parameters.clipFromWorld * vec4f(end, 1);
    var alpha = opacity;
    a.z = 0.5 * (a.z + a.w);
    b.z = 0.5 * (b.z + b.w);
    var result = Vertex(vec4f(0, 0, 2, 1), color, 0);
    if a.z < 0.0 && b.z < 0.0 {
        return result;
    }
    if a.z < 0.0 {
        let fraction = a.z / (a.z - b.z);
        a = mix(a, b, fraction);
        alpha.x = mix(alpha.x, alpha.y, fraction);
    } else if b.z < 0.0 {
        let fraction = b.z / (b.z - a.z);
        b = mix(b, a, fraction);
        alpha.y = mix(alpha.y, alpha.x, fraction);
    }
    if a.w <= 1e-8 || b.w <= 1e-8 {
        return result;
    }
    let tangent = (b.xy / b.w - a.xy / a.w) * parameters.viewport;
    let lengthSquared = dot(tangent, tangent);
    if lengthSquared <= 1e-20 {
        return result;
    }
    let normal = vec2f(-tangent.y, tangent.x) * inverseSqrt(lengthSquared);
    let corner = corners[index];
    var clip = mix(a, b, corner.x);
    clip = vec4f(clip.xy + normal * corner.y * (parameters.width + 1.0) /
                 parameters.viewport * clip.w, clip.zw);
    result.position = clip;
    result.color.a *= mix(alpha.x, alpha.y, corner.x);
    result.distance = corner.y * (parameters.width + 1.0) * 0.5;
    return result;
}

@fragment
fn fs(vertex: Vertex) -> @location(0) vec4f {
    let coverage = clamp(parameters.width * 0.5 + 0.5 - abs(vertex.distance), 0.0, 1.0);
    return vec4f(vertex.color.rgb, vertex.color.a * coverage);
}
