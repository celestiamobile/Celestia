// SPDX-License-Identifier: GPL-2.0-or-later

fn filteredGap(gap: f32, d: f32, width: f32) -> f32 {
    return mix(clamp(gap, -terrainPenumbra, terrainPenumbra), gap, d / (d + width));
}

const horizonTexels = 213.97;
const maxHorizon = 0.04;

fn traceHorizon(uv: vec2f, texel: vec2f, rate: vec2f, slope: f32, h: f32,
                spacing: f32, reachStep: f32, limit: f32) -> f32 {
    const maxClearance = 2.0;
    const filterTexels = 8.0;
    var clearance = maxClearance;
    let bias = p.heightRange.y / (2.0 * p.heightRange.z);
    var d = spacing;
    var best = 0.0;
    var bestGap = 0.0;
    let filterWidth = filterTexels * spacing;
    var stepGrowth = mix(0.034, 0.16, smoothstep(0.25, 1.0, bias * 2.0 / spacing));
    if reachStep > spacing {
        stepGrowth = max(stepGrowth, 0.034 + 0.017 * log2(reachStep / spacing));
    }
    let horizon = min(maxHorizon, horizonTexels * reachStep);
    let local = insideWindow(uv, limit * rate, p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z);
    let covered = !local && hasTerrainParent() &&
        insideWindow(uv, limit * rate, p.heightParent.xyz, p.heightPages.y, 0.0);
    let resident = covered && insideWindow(uv, limit * rate, p.heightTile.xyz, p.heightPages.x, 0.0);
    // Away from the polar fade, fixed surveys blend only detail and base.
    let pole = min(uv.y, 1.0 - uv.y) - abs(limit * rate.y);
    let fixedWindow = streamed && p.heightTile.z > 0.0 && !hasTerrainParent() &&
                      p.heightSurvey.z == 0.0 && pole * p.heightTile.w > 8.0;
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
        var e: f32;
        if local || covered || fixedWindow {
            var fine = 1.0;
            if !local {
                fine = windowWeight(uv, d * rate, p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z, resident);
            }
            var value = 0.0;
            if fine > 0.0 {
                value = fine * atlasHeight(heightDetail, detailSampler, p.heightTile.z, uv, d * rate, true);
            }
            if fine < 1.0 {
                if covered {
                    value += (1.0 - fine) * atlasHeight(heightFallback, fallbackSampler, p.heightParent.z, uv, d * rate, true);
                } else {
                    value += (1.0 - fine) * baseHeight(sampleUV, texel, true);
                }
            }
            e = p.heightRange.x + p.heightRange.y * value;
        } else {
            e = elevation(uv, texel, d * rate, true, false);
        }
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
    var reachStep = terrainPi * terrainStep(uv, texel).y;
    var spacing = reachStep;
    if hasTerrainParent() {
        let span = terrainPi / p.heightTile.z;
        spacing = min(reachStep, span * max(1.0 / p.heightTile.w, c * outsideWindow(uv)));
        let parentStep = terrainPi / (p.heightParent.z * p.heightTile.w);
        reachStep = max(reachStep, min(parentStep, maxHorizon / horizonTexels));
    }
    let limit = min(min(maxHorizon, 241.0 * reachStep), max(spacing, (p.heightRange.x + p.heightRange.y - h) / slope));
    if spacing > limit { return filteredGap(0.4, 1.0, 8.0); }
    return traceHorizon(uv, texel, rate, slope, h, spacing, reachStep, limit);
}
