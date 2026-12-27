// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var texSampler: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) intensity: f32,
}

@vertex fn vs(@location(0) pos: vec2f, @location(2) uv: vec2f, @location(9) intensity: f32) -> Vertex {
    let size = vec2f(textureDimensions(tex, 0));
    let ratio = size.y / size.x;
    let coord = vec2f(uv.x * ratio + (0.5 - ratio * 0.5), 1.0 - uv.y);
    return Vertex(vec4f(pos.x * ratio, pos.y, 0, 1), coord, intensity);
}

@fragment fn fs(input: Vertex) -> @location(0) vec4f {
    let color = textureSample(tex, texSampler, input.uv);
    return vec4f(color.rgb * input.intensity, color.a);
}
