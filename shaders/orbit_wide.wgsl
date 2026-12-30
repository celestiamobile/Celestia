// SPDX-License-Identifier: GPL-2.0-or-later
struct OrbitVertex {
    @builtin(position) position: vec4f,
    @location(0) color: vec4f,
    @location(1) side: f32,
}

@vertex fn vs(@location(0) point: vec3f, @location(8) color: vec4f, @location(10) other: vec3f,
              @location(11) scale: f32, @location(12) side: f32) -> OrbitVertex {
    return OrbitVertex(widePosition(point, other, scale), color, side);
}

@fragment fn fs(input: OrbitVertex) -> SceneLight {
    return SceneLight(wideColor(input.color, input.side), vec4f(0));
}
