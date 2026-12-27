// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(27) var regionTex0: texture_2d<f32>;
@group(0) @binding(28) var regionSampler0: sampler;
@group(0) @binding(29) var regionTex1: texture_2d<f32>;
@group(0) @binding(30) var regionSampler1: sampler;
@group(0) @binding(31) var regionTex2: texture_2d<f32>;
@group(0) @binding(32) var regionSampler2: sampler;

fn regionOwner(uv: vec2f, tile: vec3f, owners: i32) -> f32 {
    let page = vec2i(floor(uv * vec2f(2, 1) * tile.z) - floor(tile.xy)) & vec2i(3);
    return f32((owners >> u32(4 * page.y + page.x)) & 1);
}

fn slopeCoverage(uv: vec2f) -> f32 {
    if !regionalSlopes || p.regionLoaded.y > 0.0 { return 0.0; }
    let columns = i32(p.regionLoaded.w);
    let row = min(i32(uv.y * f32(columns / 2)), columns / 2 - 1);
    let cell = row * columns + i32(fract(uv.x) * f32(columns));
    let word = p.regionalBase[cell / 128][(cell / 32) % 4];
    let base = f32((word >> u32(cell % 32)) & 1);
    if p.heightTile.z <= 0.0 { return base; }
    var coverage = base;
    if hasTerrainParent() {
        coverage = mix(coverage, regionOwner(uv, p.heightParent.xyz, p.heightPages.w),
                       windowWeight(uv, vec2f(0), p.heightParent.xyz, p.heightPages.y, 0.0, false));
    }
    coverage = mix(coverage, regionOwner(uv, p.heightTile.xyz, p.heightPages.z),
                   windowWeight(uv, vec2f(0), p.heightTile.xyz, p.heightPages.x, p.heightSurvey.z, false));
    let width = sin(terrainPi * saturate(uv.y)) * p.heightTile.w;
    return mix(base, coverage, smoothstep(1.0, 16.0, width));
}

fn regionUV(i: u32, uv: vec2f) -> vec2f {
    return p.regionTransforms[i].xy + uv * p.regionTransforms[i].zw;
}

fn regionColor(v: Vertex, base: vec4f) -> vec4f {
    if p.regionLoaded.x == 0.0 { return base; }
    return vec4f(textureSample(regionTex0, regionSampler0, v.region01.xy).rgb, base.a);
}

fn globalNormal(map: texture_2d<f32>, smp: sampler, uv: vec2f) -> vec4f {
    if p.regionLoaded.y > 0.0 { return vec4f(0); }
    return textureSample(map, smp, uv);
}

fn regionNormal(v: Vertex) -> vec4f {
    var xy = vec2f(0);
    if p.regionLoaded.y > 0.0 {
        xy = 2.0 * textureSample(regionTex1, regionSampler1, v.region01.zw).rg - 1.0;
    }
    return vec4f(xy, p.regionLoaded.y, v.region2.z);
}

fn regionGround(v: Vertex, base: vec4f) -> vec4f {
    if p.regionLoaded.z == 0.0 || p.regionLoaded.y > 0.0 { return base; }
    let local = textureSample(regionTex2, regionSampler2, v.region2.xy);
    return local + (1.0 - local.a) * base;
}
