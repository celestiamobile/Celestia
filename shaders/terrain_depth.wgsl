// SPDX-License-Identifier: GPL-2.0-or-later

struct TerrainDepth {
    model: mat4x4f,
    terrainAxes: vec4f,
    terrainEye: vec4f,
    heightRange: vec4f,
    heightTile: vec4f,
    heightParent: vec4f,
    heightSurvey: vec4f,
    heightPages: vec4i,
}
@group(0) @binding(0) var<uniform> p: TerrainDepth;

const streamed = true;
const shadowBits = 0u;
fn deriveNormals() -> bool { return false; }
fn storedClearance(grid: vec2i, row: i32) -> f32 { return 0.0; }
fn terrainLight(uv: vec2f, texel: vec2f, up: vec3f, east: vec3f, c: f32, h: f32) -> f32 { return 0.0; }

@vertex fn vs(@location(0) tile: vec4f, @builtin(vertex_index) id: u32) -> @builtin(position) vec4f {
    let vertex = terrainVertex(tile, id, 0u);
    var clip = p.model * vec4f(vertex.offset, 1);
    clip.z = (clip.z + clip.w) * 0.5;
    return clip;
}

@fragment fn fs() {}
