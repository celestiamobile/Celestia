// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(2) var strips: texture_storage_2d<rgba16float, write>;

// One workgroup per row. Round samples as in the RGBA16F fragment path.
var<workgroup> tiles: array<vec2f, 256>;
var<workgroup> stats: array<vec4f, 128>;
var<workgroup> bins: array<vec4f, 128>;

fn mergeStats(a: vec4f, b: vec4f) -> vec4f {
    return vec4f(a.xyz + b.xyz, max(a.w, b.w));
}

@compute @workgroup_size(128)
fn main(@builtin(local_invocation_index) lane: u32, @builtin(workgroup_id) group: vec3u) {
    let y = group.x;
    let whiteEV = log2(p.whiteRadiance) + p.cameraEV;
    var sums = vec3f(0);
    var peak = 0.0;
    for (var x = lane; x < 256u; x += 128u) {
        let tile = quantizeToF16(sampleTile(vec2u(x, y)));
        tiles[x] = vec2f(clamp(tile.r - (p.cameraEV - 24.0), 0.0, 63.0), tile.g);
        peak = max(peak, tile.a);
        if tile.g > 0.0 {
            let light = exp2(min(tile.r - whiteEV, 0.0));
            let visibility = min(light * 64.0, 1.0);
            let weight = tile.g * visibility * visibility;
            sums += vec3f(weight, weight * light, exp2(tile.b));
        }
    }
    stats[lane] = vec4f(sums, peak);
    workgroupBarrier();

    // Eight independent partial histograms, each with 16 packed columns.
    let col = lane % 16u;
    let centers = f32(col * 4u) + vec4f(0, 1, 2, 3);
    var total = vec4f(0);
    for (var x = lane / 16u; x < 256u; x += 8u) {
        let tile = tiles[x];
        total += tile.y * max(1.0 - abs(tile.x - centers), vec4f(0));
    }
    bins[lane] = total;
    workgroupBarrier();
    if lane < 16u {
        var row = stats[lane];
        for (var i = lane + 16u; i < 128u; i += 16u) {
            total += bins[i];
            row = mergeStats(row, stats[i]);
        }
        textureStore(strips, vec2u(lane, y), total);
        stats[lane] = row;
    }
    workgroupBarrier();
    if lane == 0u {
        var row = stats[0];
        for (var i = 1u; i < 16u; i++) {
            row = mergeStats(row, stats[i]);
        }
        textureStore(strips, vec2u(16, y), vec4f(log2(max(row.xyz, vec3f(exp2(-60.0)))), row.w));
    }
}
