// SPDX-License-Identifier: GPL-2.0-or-later
@vertex fn vs(@location(0) point: vec3f) -> @builtin(position) vec4f {
    return nativePosition(point);
}

@fragment fn fs() -> @location(0) vec4f {
    return line.color;
}
