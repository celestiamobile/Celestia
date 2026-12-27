// SPDX-License-Identifier: GPL-2.0-or-later

fn filteredGap(gap: f32, d: f32, width: f32) -> f32 {
    return mix(clamp(gap, -terrainPenumbra, terrainPenumbra), gap, d / (d + width));
}

const horizonTexels = 213.97;
const maxHorizon = 0.04;

fn traceHorizon(uv: vec2f, texel: vec2f, rate: vec2f, slope: f32, h: f32,
                spacing: f32, limit: f32) -> f32 {
    const maxClearance = 2.0;
    const filterTexels = 8.0;
    var clearance = maxClearance;
    let bias = p.heightRange.y / (2.0 * p.heightRange.z);
    var d = spacing;
    var best = 0.0;
    var bestGap = 0.0;
    let filterWidth = filterTexels * spacing;
    let stepGrowth = mix(0.034, 0.16, smoothstep(0.25, 1.0, bias * 2.0 / spacing));
    let horizon = min(maxHorizon, horizonTexels * spacing);
    // March to the horizon, then refine on both sides of the lowest unfiltered gap.
    const marchSteps = 64;
    for (var i = 0; i < marchSteps + 6; i++) {
        let refining = i >= marchSteps;
        if refining {
            var tap = i - marchSteps - 3;
            if tap >= 0 { tap++; }
            let stepSize = (best * min(stepGrowth, 0.16) + spacing) * 0.25;
            d = best + f32(tap) * stepSize;
            if d > limit { break; }
            if d < spacing { continue; }
        }
        let sampleUV = uv + d * rate;
        if sampleUV.y <= 0.0 || sampleUV.y >= 1.0 {
            if i == 0 { return filteredGap(0.4, 1.0, filterTexels); }
            if !refining { i = marchSteps - 1; }
            continue;
        }
        let e = p.heightRange.x + p.heightRange.y * baseHeight(sampleUV, texel, true);
        let gap = slope + 0.5 * d + (h + bias - e) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
        if refining { continue; }
        if i == 0 || gap < bestGap {
            bestGap = gap;
            best = d;
        }
        if clearance <= -maxClearance { break; }
        let next = min(horizon, d * (1.0 + stepGrowth) + spacing);
        if d >= horizon || next > limit { i = marchSteps - 1; }
        d = next;
    }
    return max(clearance, -maxClearance);
}

fn terrainLight(uv: vec2f, texel: vec2f, up: vec3f, east: vec3f, c: f32, h: f32) -> f32 {
    let light = p.direction[0].xyz;
    let vertical = dot(up, light);
    if vertical <= 0.0 || vertical > 0.9999 || c < 0.01 {
        return filteredGap(0.4, 1.0, 8.0);
    }
    let dir = vec2f(dot(east, light), -dot(cross(up, east), light));
    let horizontal = length(dir);
    let slope = vertical / horizontal;
    let rate = dir / (horizontal * terrainPi * vec2f(2.0 * c, 1.0));
    let spacing = terrainPi * texel.y;
    let limit = min(min(maxHorizon, 241.0 * spacing), max(spacing, (p.heightRange.x + p.heightRange.y - h) / slope));
    if spacing > limit { return filteredGap(0.4, 1.0, 8.0); }
    return traceHorizon(uv, texel, rate, slope, h, spacing, limit);
}
