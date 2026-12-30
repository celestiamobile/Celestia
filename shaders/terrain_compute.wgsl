// SPDX-License-Identifier: GPL-2.0-or-later

struct ShadowParams {
    direction: array<vec4f, 1>,
    terrainAxes: vec4f,
    heightRange: vec4f,
    heightTile: vec4f,
    heightParent: vec4f,
    heightSurvey: vec4f,
    heightPages: vec4i,
}
@group(0) @binding(0) var<uniform> p: ShadowParams;
@group(0) @binding(1) var<storage, read> patches: array<vec4f>;
@group(0) @binding(2) var horizons: texture_storage_2d<rgba16float, write>;
const terrainPenumbra = 0.006;
fn deriveNormals() -> bool { return false; }
fn storedClearance(grid: vec2i, row: i32) -> f32 { return 0.0; }

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3u) {
    if id.x >= 289u { return; }
    let tile = patches[id.y];
    let grid = vec2i(i32(id.x % 17u), i32(id.x / 17u));
    let uv = tile.xy + vec2f(grid) * (tile.z * vec2f(0.5, 1));
    // Half floats represent all 11-bit integers exactly.
    let bits = bitcast<u32>(terrainPoint(uv, grid, -1).clearance);
    textureStore(horizons, id.xy, vec4f(f32(bits & 2047u), f32((bits >> 11u) & 2047u), f32(bits >> 22u), 0));
}
