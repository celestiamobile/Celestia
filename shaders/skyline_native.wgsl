// SPDX-License-Identifier: GPL-2.0-or-later
@vertex fn vs(@location(0) point: vec3f) -> @builtin(position) vec4f {
    return nativePosition(point);
}

@fragment fn fs(@builtin(position) position: vec4f) -> @location(0) vec4f {
    checkDepth(position);
    return line.color;
}
