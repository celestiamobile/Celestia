// SPDX-License-Identifier: GPL-2.0-or-later
@vertex fn vs(@location(0) point: vec3f) -> @builtin(position) vec4f {
    return nativePosition(point);
}

@fragment fn fs(@builtin(position) position: vec4f) -> SceneLight {
    checkDepth(position);
    return SceneLight(line.color, vec4f(0));
}
