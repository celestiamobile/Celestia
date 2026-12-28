// SPDX-License-Identifier: GPL-2.0-or-later

@vertex fn vs(@location(0) tile: vec4f, @builtin(vertex_index) id: u32, @builtin(instance_index) instance: u32) -> Vertex {
    var grid = vec2u(id % 17u, id / 17u);
    let mask = u32(tile.w);
    if (grid.x == 0u && (mask & 1u) != 0u) || (grid.x == 16u && (mask & 2u) != 0u) {
        grid.y -= grid.y & 1u;
    }
    if (grid.y == 0u && (mask & 4u) != 0u) || (grid.y == 16u && (mask & 8u) != 0u) {
        grid.x -= grid.x & 1u;
    }
    let stepUV = tile.z * vec2f(0.5, 1);
    let uv = tile.xy + vec2f(grid) * stepUV;
    var shift = 0u;
    if grid.x == 0u { shift = 3u; }
    else if grid.x == 16u { shift = 6u; }
    else if grid.y == 0u { shift = 9u; }
    else if grid.y == 16u { shift = 12u; }
    let weights = mask >> 4u;
    let weight = f32((weights >> shift) & 7u) * 0.125;
    let delta = vec2f(grid & vec2u(1)) * vec2f(1, -1);
    var moving = weight > 0.0;
    if (shadowBits & 8u) != 0u {
        moving = (weights & 7u) != 0u ||
                 (grid.x <= 1u && (weights & (7u << 3u)) != 0u) ||
                 (grid.x >= 15u && (weights & (7u << 6u)) != 0u) ||
                 (grid.y <= 1u && (weights & (7u << 9u)) != 0u) ||
                 (grid.y >= 15u && (weights & (7u << 12u)) != 0u);
    }
    let odd = any(delta != vec2f(0));
    let count = select(1, 3, moving && odd);
    var point: TerrainPoint;
    var parentOffset = vec3f(0);
    var parentNormal = vec3f(0);
    var parentClearance = 0.0;
    for (var i = 0; i < count; i++) {
        let d = delta * stepUV;
        let side = vec3f(0, -1, 1)[i];
        let row = select(-1, i32(p.terrainAxes.w) + i32(instance), p.terrainAxes.w >= 0.0);
        let sample = terrainPoint(uv + d * side, vec2i(grid) + vec2i(delta * side), row);
        if i == 0 {
            point = sample;
        } else {
            parentOffset += sample.position - p.terrainEye.xyz;
            parentNormal += sample.normal;
            parentClearance += sample.clearance;
        }
    }
    var offset = point.position - p.terrainEye.xyz;
    if count == 3 && weight > 0.0 {
        offset = mix(offset, parentOffset * 0.5, weight);
        point.position = offset + p.terrainEye.xyz;
        point.normal = mix(point.normal, parentNormal * 0.5, weight);
    }
    var v = vertex(point.position, offset, point.normal, uv, point.tangent);
    // REGION_VERTEX
    v.groundUV = vec3f(p.groundTransform.xy + uv * p.groundTransform.zw, sign(p.groundTransform.z));
    v.cloudUV = p.cloudTransform.xy + uv * p.cloudTransform.zw + vec2f(p.cloudOffset, 0);
    v.clearance = vec4f(point.clearance, select(point.clearance, parentClearance * 0.5, count == 3),
                        select(0.0, weight, count == 3), f32(odd));
    return v;
}
