// SPDX-License-Identifier: GPL-2.0-or-later
@vertex fn vs(@location(0) point: vec3f) -> @builtin(position) vec4f {
    let p = project(point);
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

@fragment fn fs() -> @location(0) vec4f {
    return line.color;
}
