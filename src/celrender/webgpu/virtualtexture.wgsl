// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct VirtualTextureNode {
    children: vec4u,
    rectangle: vec4f,
    atlas: vec4f,
    storage: vec4u, // Layer, tile width/height; metadata node w holds the anisotropy limit.
}

@group(0) @binding(21) var<storage, read> ringTiles: array<VirtualTextureNode>;

fn virtualCoordinate(uv: vec2f, metadata: VirtualTextureNode) -> vec2f {
    return select(fract(uv), clamp(uv, vec2f(0), vec2f(1)), metadata.rectangle.xy != vec2f(0));
}

fn sampleAtlasLevel(image: texture_2d_array<f32>, imageFiltering: sampler, origin: vec2f,
                    size: vec2f, layer: i32, local: vec2f, lod: f32) -> vec4f {
    let dimensions = vec2f(textureDimensions(image, u32(lod)));
    let mipSize = max(size / exp2(lod), vec2f(1));
    let halfTexel = 0.5 / mipSize;
    let uv = origin + clamp(local, halfTexel, 1.0 - halfTexel) * mipSize / dimensions;
    return textureSampleLevel(image, imageFiltering, uv, layer, lod);
}

fn sampleVirtualNode(image: texture_2d_array<f32>, imageFiltering: sampler, resident: VirtualTextureNode,
                     coordinate: vec2f, dx: vec2f, dy: vec2f) -> vec4f {
    if resident.atlas.z == 0.0 {
        return vec4f(0);
    }
    let dimensions = vec2f(textureDimensions(image));
    let tileScale = vec2f(resident.storage.yz) / dimensions;
    let scale = tileScale / resident.rectangle.zw;
    let ddx = dx * scale * dimensions;
    let ddy = dy * scale * dimensions;
    let lod = clamp(0.5 * log2(max(max(dot(ddx, ddx), dot(ddy, ddy)), 1e-20)), 0.0, resident.atlas.w);
    let localUV = (coordinate - resident.rectangle.xy) / resident.rectangle.zw;
    if min(resident.storage.y, resident.storage.z) < u32(exp2(ceil(lod))) {
        let low = sampleAtlasLevel(image, imageFiltering, resident.atlas.xy, vec2f(resident.storage.yz),
                                   i32(resident.storage.x), localUV, floor(lod));
        let high = sampleAtlasLevel(image, imageFiltering, resident.atlas.xy, vec2f(resident.storage.yz),
                                    i32(resident.storage.x), localUV, ceil(lod));
        return mix(low, high, fract(lod));
    }
    let halfTexel = 0.5 * exp2(ceil(lod)) / vec2f(resident.storage.yz);
    let local = clamp(localUV, halfTexel, 1.0 - halfTexel);
    return textureSampleLevel(image, imageFiltering, resident.atlas.xy + local * tileScale,
                              i32(resident.storage.x), lod);
}

struct VirtualFootprint {
    axis: vec2f,
    dx: vec2f,
    dy: vec2f,
    taps: u32,
}

fn virtualFootprint(resident: VirtualTextureNode, dx: vec2f, dy: vec2f, limit: u32) -> VirtualFootprint {
    let density = vec2f(resident.storage.yz) / resident.rectangle.zw;
    let x = dx * density;
    let y = dy * density;
    // Principal axes of the texel-space footprint, including sheared/parallel derivatives.
    let a = x.x * x.x + y.x * y.x;
    let b = x.x * x.y + y.x * y.y;
    let c = x.y * x.y + y.y * y.y;
    let discriminant = length(vec2f(a - c, 2.0 * b));
    let majorSquared = max(0.5 * (a + c + discriminant), 0.0);
    let major = sqrt(majorSquared);
    let determinant = x.x * y.y - x.y * y.x;
    let minor = sqrt(max(determinant * determinant / max(majorSquared, 1e-20), 0.0));
    let filteredMinor = max(max(minor, major / f32(limit)), 1.0);
    let taps = u32(clamp(ceil(major / filteredMinor), 1.0, f32(limit)));
    var axis = vec2f(1, 0);
    if b != 0.0 {
        axis = normalize(vec2f(b, majorSquared - a));
    } else if c > a {
        axis = vec2f(0, 1);
    }
    return VirtualFootprint(axis * major / density,
                            axis * (major / f32(taps)) / density,
                            vec2f(-axis.y, axis.x) * minor / density, taps);
}

fn sampleRingTexture(image: texture_2d_array<f32>, imageFiltering: sampler, uv: vec2f, footprint: f32) -> vec4f {
    if ringTiles[0].atlas.z == 0.0 {
        let width = f32(textureDimensions(image).x);
        let levels = f32(textureNumLevels(image) - 1u);
        let maxLod = min(levels, select(log2(width), log2(width) - 1.0, width > 2.0));
        let lod = clamp(log2(max(footprint * width, 1.0)), 0.0, maxLod);
        return textureSampleLevel(image, imageFiltering, uv, 0, lod);
    }
    let coordinate = virtualCoordinate(uv, ringTiles[0]);
    var index = 1u + u32(coordinate.x >= 0.5);
    var resident = VirtualTextureNode(vec4u(0), vec4f(0), vec4f(0), vec4u(0));
    for (var level = 0u; level < 31u; level++) {
        let node = ringTiles[index];
        if node.atlas.z != 0.0 {
            resident = node;
        }
        let center = node.rectangle.xy + node.rectangle.zw * 0.5;
        let child = node.children[u32(coordinate.x >= center.x) + 2u * u32(coordinate.y >= center.y)];
        if child == 0u {
            break;
        }
        index = child;
    }
    var filtered = resident;
    let width = f32(filtered.storage.y);
    filtered.atlas.w = min(filtered.atlas.w, select(log2(width), log2(width) - 1.0, width > 2.0));
    return sampleVirtualNode(image, imageFiltering, filtered, coordinate, vec2f(footprint, 0), vec2f(0));
}
