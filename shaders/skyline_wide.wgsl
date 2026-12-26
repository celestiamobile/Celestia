// SPDX-License-Identifier: GPL-2.0-or-later
struct LineVertex {
    @builtin(position) position: vec4f,
    @location(0) side: f32,
}

@vertex fn vs(@location(0) point: vec3f, @location(10) other: vec3f,
              @location(11) scale: f32, @location(12) side: f32) -> LineVertex {
    let p = project(point);
    let q = project(other);
    // A collapsed strip vertex still shares triangles with its neighbors.
    let unexpanded = LineVertex(vec4f(p.xy, 0.5 * (p.z + p.w), p.w), side);
    if p.w == 0.0 || q.w == 0.0 {
        return unexpanded;
    }
    let center = p.xy / p.w;
    let direction = q.xy / q.w - center;
    if all(direction == vec2f(0.0)) {
        return unexpanded;
    }
    let delta = normalize(direction);
    let offset = vec2f(delta.y, -delta.x) * line.width * scale;
    return LineVertex(vec4f((center + offset) * p.w, 0.5 * (p.z + p.w), p.w), side);
}

@fragment fn fs(input: LineVertex) -> @location(0) vec4f {
    let halfPx = fwidth(input.side) * 0.5;
    let coverage = 1.0 - smoothstep(line.edge - halfPx, line.edge + halfPx, abs(input.side));
    return vec4f(line.color.rgb, line.color.a * coverage);
}
