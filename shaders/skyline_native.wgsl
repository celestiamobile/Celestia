// SPDX-License-Identifier: GPL-2.0-or-later
@vertex fn vs(@location(0) point: vec3f) -> @builtin(position) vec4f {
    var p = project(point);
    // Metal picks the row above an exact horizontal boundary; GL picks the row below.
    let halfHeight = line.width.y;
    if halfHeight > 0.0 && p.w > 0.0 && fract((1.0 - p.y / p.w) * halfHeight) == 0.0 {
        p.y -= p.w / (256.0 * halfHeight);
    }
    return vec4f(p.xy, 0.5 * (p.z + p.w), p.w);
}

@fragment fn fs() -> @location(0) vec4f {
    return line.color;
}
