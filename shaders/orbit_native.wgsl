// SPDX-License-Identifier: GPL-2.0-or-later
struct OrbitVertex {
    @builtin(position) position: vec4f,
    @location(0) color: vec4f,
}

@vertex fn vs(@location(0) point: vec3f, @location(8) color: vec4f) -> OrbitVertex {
    return OrbitVertex(nativePosition(point), color);
}

@fragment fn fs(input: OrbitVertex) -> SceneLight {
    return SceneLight(input.color, vec4f(0));
}
