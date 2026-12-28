// SPDX-License-Identifier: GPL-2.0-or-later

// The engine packs active maps consecutively. Material UVs use the packed
// index for Celestia meshes and the original semantic index for glTF.
fn mapIndex(semantic: u32) -> u32 {
    let bit = 1u << semantic;
    return select(7u, countOneBits(mapMask & (bit - 1u)), (mapMask & bit) != 0u);
}

fn mapUV(v: Vertex, slot: u32) -> vec2f {
    if slot == mapIndex(7u) { return v.cloudUV; }
    if !gltf && slot == mapIndex(6u) { return v.groundUV.xy; }
    var index = slot;
    if gltf {
        for (var i = 0u; i < 5u; i++) {
            if slot == mapIndex(i) { index = i; break; }
        }
    }
    let uv = array(v.uv01.xy, v.uv01.zw, v.uv23.xy, v.uv23.zw, v.uv45.xy, v.uv45.zw);
    return uv[min(index, 5u)];
}

@fragment fn fs(v: Vertex, @builtin(front_facing) front: bool) -> SceneLight {
    var maps: array<vec4f, 8>;
    let count = countOneBits(mapMask);
    // SAMPLES
    maps[7] = vec4f(1);
    var base = maps[mapIndex(0u)];
    if gltf {
        return gltfShade(v, front, base, maps[mapIndex(1u)], maps[mapIndex(2u)],
                         maps[mapIndex(3u)], maps[mapIndex(4u)]);
    }
    if particle { return sceneLight(vec4f(v.tint.rgb * base.rgb * p.exposure, v.tint.a * base.a)); }
    maps[7] = vec4f(0);
    var gloss = maps[mapIndex(2u)];
    if mesh && mapIndex(2u) == 7u { gloss = vec4f(1); }
    var overlay = maps[mapIndex(5u)];
    var albedo = maps[mapIndex(6u)] * v.groundUV.z;
    var regional = vec4f(0);
    // REGIONAL_MAPS
    return shade(v, true, base, maps[mapIndex(1u)], gloss, maps[mapIndex(3u)],
                 maps[mapIndex(4u)], overlay, albedo, maps[mapIndex(7u)].a, regional);
}
