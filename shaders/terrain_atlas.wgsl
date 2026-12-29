// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(23) var heightDetail: texture_2d<f32>;
@group(0) @binding(24) var detailSampler: sampler;
@group(0) @binding(25) var heightFallback: texture_2d<f32>;
@group(0) @binding(26) var fallbackSampler: sampler;

fn detailWeight(pos: vec2f, mask: i32) -> f32 {
    let i = vec2i(floor(pos - 0.5));
    if any(i < vec2i(-1)) || any(i > vec2i(3)) { return 0.0; }
    let pages = u32(mask) >> u32((i.y + 1) * 6 + i.x + 1);
    let f = saturate(4.0 * fract(pos - 0.5) - 1.5);
    let top = mix(f32(pages & 1u), f32((pages >> 1u) & 1u), f.x);
    let bottom = mix(f32((pages >> 6u) & 1u), f32((pages >> 7u) & 1u), f.x);
    // A missing page contributes at least a quarter of the filter at its corner.
    return smoothstep(0.75 + 2.0 / p.heightTile.w, 1.0, mix(top, bottom, f.y));
}

fn windowPosition(uv: vec2f, offsetUV: vec2f, tile: vec3f) -> vec2f {
    let scale = vec2f(2, 1) * tile.z;
    var pos = (uv * scale - floor(tile.xy)) + offsetUV * scale;
    pos.x -= scale.x * floor(pos.x / scale.x);
    return pos;
}

fn windowWeight(uv: vec2f, offsetUV: vec2f, tile: vec3f, pages: i32, fade: f32, resident: bool) -> f32 {
    let pos = windowPosition(uv, offsetUV, tile);
    let offset = abs(pos - fract(tile.xy) - 1.5);
    let edge = select(max(offset.x, offset.y), offset.y, tile.z == 2.0);
    var coverage = 1.0;
    if !resident { coverage = detailWeight(pos, pages); }
    return coverage * (1.0 - fade * smoothstep(0.65, 1.0, edge));
}

fn atlasHeight(map: texture_2d<f32>, smp: sampler, rows: f32, uv: vec2f, offsetUV: vec2f, manualFilter: bool) -> f32 {
    let scale = vec2f(2, 1) * rows;
    var value: f32;
    if manualFilter || p.heightSurvey.w != 0.0 {
        // Apply fine offsets locally so they survive beyond 2^24 global columns.
        let cell = (4.0 * fract(uv * scale * 0.25) + offsetUV * scale) * p.heightTile.w;
        value = filteredHeight(map, cell - 0.5, true);
    } else {
        value = textureSampleLevel(map, smp, uv * scale * (p.heightTile.w / vec2f(textureDimensions(map))), 0.0).r;
    }
    return p.heightSurvey.x + p.heightSurvey.y * value;
}

fn hasTerrainParent() -> bool {
    return streamed && p.heightParent.z > 0.0 && p.heightParent.w == 0.0;
}

fn outsideWindow(uv: vec2f) -> f32 {
    let scale = vec2f(2, 1) * p.heightTile.z;
    var pos = uv * scale - p.heightTile.xy - 1.5;
    pos.x -= scale.x * round(pos.x / scale.x);
    return max(0.0, max(abs(pos.x), abs(pos.y)) - 1.0);
}

fn terrainStep(uv: vec2f, texel: vec2f) -> vec2f {
    if !streamed || p.heightTile.z == 0.0 { return texel; }
    var stepSize = 1.0 / (p.heightTile.z * p.heightTile.w);
    if hasTerrainParent() {
        let weight = windowWeight(uv, vec2f(0), p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z, false);
        stepSize = mix(1.0 / (p.heightParent.z * p.heightTile.w), stepSize, weight);
    }
    return vec2f(0.5, 1) * stepSize;
}

fn elevation(uv: vec2f, texel: vec2f, offsetUV: vec2f, manualFilter: bool, outgoing: bool) -> f32 {
    if !streamed || p.heightTile.z == 0.0 {
        return p.heightRange.x + p.heightRange.y * baseHeight(uv + offsetUV, texel, manualFilter);
    }
    let polar = smoothstep(1.0, 16.0, sin(terrainPi * saturate(uv.y + offsetUV.y)) * p.heightTile.w);
    var old = 0.0;
    if outgoing {
        old = windowWeight(uv, offsetUV, p.heightParent.xyz, p.heightPages.y, 0.0, false);
    }
    let available = select(polar * (1.0 - old), 0.0, outgoing && p.heightParent.w >= 0.0);
    var fine = 0.0;
    if available > 0.0 {
        fine = available * windowWeight(uv, offsetUV, p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z, false);
    }
    var value = 0.0;
    if fine > 0.0 {
        value = fine * atlasHeight(heightDetail, detailSampler, p.heightTile.z, uv, offsetUV, manualFilter);
    }
    var parent = polar * old;
    if fine < polar && hasTerrainParent() {
        parent = (polar - fine) * windowWeight(uv, offsetUV, p.heightParent.xyz, p.heightPages.y, 0.0, false);
    }
    if parent > 0.0 {
        value += parent * atlasHeight(heightFallback, fallbackSampler, p.heightParent.z, uv, offsetUV, manualFilter);
    }
    let remaining = 1.0 - fine - parent;
    if remaining > 0.0 { value += remaining * baseHeight(uv + offsetUV, texel, manualFilter); }
    return p.heightRange.x + p.heightRange.y * value;
}

fn insideWindow(uv: vec2f, delta: vec2f, tile: vec3f, mask: i32, fade: f32) -> bool {
    if !streamed || tile.z == 0.0 { return false; }
    let a = windowPosition(uv, vec2f(0), tile);
    let b = a + delta * vec2f(2, 1) * tile.z;
    if fade != 0.0 {
        let center = fract(tile.xy) + 1.5;
        if any(max(abs(a - center), abs(b - center)) >= vec2f(0.65)) { return false; }
    }
    let i = vec2i(clamp(floor((a + b) * 0.5 - 0.5), vec2f(0), vec2f(2)));
    let pages = u32(mask) >> u32((i.y + 1) * 6 + i.x + 1);
    let lo = min(a, b) - vec2f(i);
    let hi = max(a, b) - vec2f(i);
    let needed = select(select(0xc3u, 0x41u, hi.x < 0.875), 0x82u, lo.x > 1.125)
               & select(select(0xc3u, 0x03u, hi.y < 0.875), 0xc0u, lo.y > 1.125);
    let pole = min(uv.y, 1.0 - uv.y) - abs(delta.y);
    return (pages & needed) == needed && all(lo > vec2f(0.125)) &&
           all(hi < vec2f(1.875)) && pole * p.heightTile.w > 8.0;
}

fn terrainGradient(uv: vec2f, texel: vec2f, stepUV: vec2f, radius: f32, c: f32, outgoing: bool) -> vec2f {
    let spacing = 2.0 * p.heightRange.y / (p.heightRange.z * terrainPi * radius);
    let delta = max(stepUV, min(vec2f(0.25), spacing * vec2f(0.5 / c, 1.0)));
    if !streamed {
        let dx = vec2f(delta.x, 0);
        let dy = vec2f(0, delta.y);
        return vec2f(elevation(uv + dx, texel, vec2f(0), false, false) - elevation(uv - dx, texel, vec2f(0), false, false),
                     elevation(uv + dy, texel, vec2f(0), false, false) - elevation(uv - dy, texel, vec2f(0), false, false)) / (delta * radius);
    }
    let local = !outgoing && insideWindow(uv - delta, 2.0 * delta, p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z);
    let deep = select(p.heightTile.z, p.heightParent.z, outgoing) * p.heightTile.w > 8388608.0;
    var samples: vec4f;
    for (var i = 0; i < 4; i++) {
        let d = select(vec2f(0, delta.y), vec2f(delta.x, 0), i < 2);
        let offset = select(d, -d, (i & 1) != 0);
        let tap = select(uv + offset, uv, deep);
        let shift = select(vec2f(0), offset, deep);
        if local {
            samples[i] = p.heightRange.x + p.heightRange.y *
                atlasHeight(heightDetail, detailSampler, p.heightTile.z, tap, shift, deep);
        } else {
            samples[i] = elevation(tap, texel, shift, deep, outgoing);
        }
    }
    return (samples.xz - samples.yw) / (delta * radius);
}
