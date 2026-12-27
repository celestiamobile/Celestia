// SPDX-License-Identifier: GPL-2.0-or-later
struct LineVertex {
    @builtin(position) position: vec4f,
    @location(0) side: f32,
}

@vertex fn vs(@location(0) point: vec3f, @location(10) other: vec3f,
              @location(11) scale: f32, @location(12) side: f32) -> LineVertex {
    return LineVertex(widePosition(point, other, scale), side);
}

@fragment fn fs(input: LineVertex) -> SceneLight {
    let color = wideColor(line.color, input.side);
    checkDepth(input.position);
    return SceneLight(color, vec4f(0));
}
