// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(21) var heightMap: texture_2d<f32>;
@group(0) @binding(22) var heightSampler: sampler;
const terrainPi = 3.141592653589793;

fn heightTap(map: texture_2d<f32>, cell: vec2i, atlas: bool) -> f32 {
    let value = textureLoad(map, cell, 0);
    if select(p.heightRange.w, p.heightSurvey.w, atlas) == 0.0 { return value.r; }
    return (256.0 * value.r + select(value.a, value.g, atlas)) / 257.0;
}

fn filteredHeight(map: texture_2d<f32>, cell: vec2f, atlas: bool) -> f32 {
    let size = vec2i(textureDimensions(map));
    let f = fract(cell);
    var i = vec2i(floor(cell));
    var j: vec2i;
    if atlas {
        i &= size - 1;
        j = (i + 1) & (size - 1);
    } else {
        if i.x < 0 { i.x += size.x; }
        j = vec2i(select(i.x + 1, 0, i.x + 1 == size.x), min(i.y + 1, size.y - 1));
    }
    return mix(mix(heightTap(map, i, atlas), heightTap(map, vec2i(j.x, i.y), atlas), f.x),
               mix(heightTap(map, vec2i(i.x, j.y), atlas), heightTap(map, j, atlas), f.x), f.y);
}

fn baseHeight(uv: vec2f, texel: vec2f, shadowRay: bool) -> f32 {
    if !shadowRay && p.heightRange.w == 0.0 {
        let baseUV = vec2f(uv.x, clamp(uv.y, texel.y * 0.5, 1.0 - texel.y * 0.5));
        return textureSampleLevel(heightMap, heightSampler, baseUV, 0.0).r;
    }
    // Decode both bytes before filtering, including across the longitude seam.
    let size = vec2i(textureDimensions(heightMap));
    var cell = vec2f(fract(uv.x), uv.y) * vec2f(size) - 0.5;
    cell.y = clamp(cell.y, 0.0, f32(size.y - 1));
    return filteredHeight(heightMap, cell, false);
}

// Match terrain.glsl's exact quadrant split at the seam and poles.
fn turnSinCos(turn: f32) -> vec2f {
    let quadrant = round(turn * 4.0);
    let x = (turn * 4.0 - quadrant) * (0.5 * terrainPi);
    let x2 = x * x;
    let s = x + x * x2 * (-1.6666654611e-1 + x2 * (8.3321608736e-3 - x2 * 1.9515295891e-4));
    let c = 1.0 + x2 * (-0.5 + x2 * (4.166664568298827e-2 + x2 * (-1.388731625493765e-3 + x2 * 2.443315711809948e-5)));
    let i = i32(quadrant) & 3;
    let v = select(vec2f(c, -s), vec2f(s, c), (i & 1) == 0);
    return select(-v, v, i < 2);
}

struct TerrainPoint {
    position: vec3f,
    normal: vec3f,
    tangent: vec3f,
    clearance: f32,
}

fn terrainPoint(uv: vec2f) -> TerrainPoint {
    let lon = turnSinCos(uv.x);
    let lat = turnSinCos(0.25 - 0.5 * uv.y);
    let c = lat.y;
    var normal = vec3f(c * lon.y, lat.x, -c * lon.x);
    let tangent = vec3f(-lon.x, 0.0, -lon.y);
    let texel = 1.0 / vec2f(textureDimensions(heightMap));
    let h = elevation(uv, texel, vec2f(0), false, false);
    let axisLength = length(p.terrainAxes.xyz * normal);
    let radius = 1.0 + h / axisLength;
    let position = normal * radius;
    let clearance = terrainLight(uv, texel, normal, tangent, c, h);
    if deriveNormals() && c > 0.00001 && p.heightRange.y > 0.0 {
        var delta = terrainStep(uv, texel);
        if hasTerrainParent() {
            delta = min(delta, max(0.03125, outsideWindow(uv)) / (vec2f(2, 1) * p.heightTile.z));
        }
        let weight = select(0.0, p.heightParent.w, streamed);
        var gradient = vec2f(0);
        if weight < 1.0 { gradient = terrainGradient(uv, texel, delta, radius, c, false); }
        if weight > 0.0 {
            let oldRadius = 1.0 + elevation(uv, texel, vec2f(0), false, true) / axisLength;
            let stepUV = vec2f(0.5, 1) / (p.heightParent.z * p.heightTile.w);
            gradient = mix(gradient, terrainGradient(uv, texel, stepUV, oldRadius, c, true), weight);
        }
        normal = normalize(normal - tangent * (gradient.x / (4.0 * terrainPi * c))
                           + cross(normal, tangent) * (gradient.y / (2.0 * terrainPi)));
    }
    return TerrainPoint(position, normal, tangent, clearance);
}

@vertex fn vs(@location(0) tile: vec4f, @builtin(vertex_index) id: u32) -> Vertex {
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
        let sample = terrainPoint(uv + d * vec3f(0, -1, 1)[i]);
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
