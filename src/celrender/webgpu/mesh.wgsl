// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct Parameters {
    clipFromModel: mat4x4f,
    normalFromModel: mat4x4f,
    viewFromModel: mat4x4f,
    lightDirectionAmbient: vec4f,
    lightColor: vec4f,
    diffuseColor: vec4f,
    specularColorPower: vec4f,
    emissiveColorLunar: vec4f,
    maps: vec4u,
    uvTransform: vec4f,
    virtualMaps: vec4u,
    effects: vec4f,
    planetAxes: vec4f,
    lightModel: vec4f,
    eyeModel: vec4f,
    atmosphere: ScatteringParameters,
    cloudShadow: vec4f,
    eclipses: EclipseShadows,
    ringShadow: RingShadowParameters,
    raster: vec4f,
    additionalLights: array<AdditionalLight, 7>,
}

@group(0) @binding(0) var<uniform> parameters: Parameters;
@group(0) @binding(1) var diffuseTexture: texture_2d_array<f32>;
@group(0) @binding(2) var filtering: sampler;
@group(0) @binding(3) var normalTexture: texture_2d_array<f32>;
@group(0) @binding(4) var specularTexture: texture_2d_array<f32>;
@group(0) @binding(5) var emissiveTexture: texture_2d_array<f32>;
@group(0) @binding(6) var overlayTexture: texture_2d_array<f32>;
@group(0) @binding(7) var cloudShadowTexture: texture_2d_array<f32>;
@group(0) @binding(8) var ringShadowTexture: texture_2d_array<f32>;
@group(0) @binding(9) var ringShadowFiltering: sampler;

@group(0) @binding(10) var<storage, read> diffuseTiles: array<VirtualTextureNode>;
@group(0) @binding(11) var<storage, read> normalTiles: array<VirtualTextureNode>;
@group(0) @binding(12) var<storage, read> specularTiles: array<VirtualTextureNode>;
@group(0) @binding(13) var<storage, read> emissiveTiles: array<VirtualTextureNode>;
@group(0) @binding(14) var<storage, read> overlayTiles: array<VirtualTextureNode>;
@group(0) @binding(15) var<storage, read> cloudTiles: array<VirtualTextureNode>;
@group(0) @binding(16) var normalFiltering: sampler;
@group(0) @binding(17) var specularFiltering: sampler;
@group(0) @binding(18) var emissiveFiltering: sampler;
@group(0) @binding(19) var overlayFiltering: sampler;
@group(0) @binding(20) var cloudFiltering: sampler;

override specializeMaterial: bool = false;
override materialFeatures: u32 = 0u;
override materialNightMap: u32 = 0u;
override materialLighting: u32 = 0u;
override materialLightCount: u32 = 0u;
override materialVirtualMaps: u32 = 0u;
override materialEclipses: bool = true;
override materialRings: bool = true;
override materialSpecular: bool = true;
override materialLunar: bool = true;
override materialPrimaryEclipses: u32 = 4u;
override materialOtherEclipses: u32 = 4u;

fn meshMaps() -> vec4u {
    if specializeMaterial {
        return vec4u(materialFeatures, materialNightMap, materialLighting, materialLightCount);
    }
    return parameters.maps;
}

fn meshVirtualMaps() -> u32 {
    if specializeMaterial {
        return materialVirtualMaps;
    }
    return parameters.virtualMaps.x;
}

fn virtualNode(map: u32, index: u32) -> VirtualTextureNode {
    switch map {
        case 0u: { return diffuseTiles[index]; }
        case 1u: { return normalTiles[index]; }
        case 2u: { return specularTiles[index]; }
        case 3u: { return emissiveTiles[index]; }
        case 4u: { return overlayTiles[index]; }
        default: { return cloudTiles[index]; }
    }
}

fn virtualResident(map: u32, coordinate: vec2f) -> VirtualTextureNode {
    var index = 1u + u32(coordinate.x >= 0.5);
    var resident = VirtualTextureNode(vec4u(0), vec4f(0), vec4f(0), vec4u(0));
    for (var level = 0u; level < 31u; level++) {
        let node = virtualNode(map, index);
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
    return resident;
}

fn sampleMapped(image: texture_2d_array<f32>, imageFiltering: sampler, map: u32, uv: vec2f, dx: vec2f, dy: vec2f) -> vec4f {
    if (meshVirtualMaps() & (1u << map)) == 0u {
        return textureSampleGrad(image, imageFiltering, uv, 0, dx, dy);
    }
    let metadata = virtualNode(map, 0u);
    let coordinate = virtualCoordinate(uv, metadata);
    let resident = virtualResident(map, coordinate);
    let limit = clamp(metadata.storage.w, 1u, 16u);
    if limit == 1u || resident.atlas.z == 0.0 {
        return sampleVirtualNode(image, imageFiltering, resident, coordinate, dx, dy);
    }
    let footprint = virtualFootprint(resident, dx, dy, limit);
    var color = vec4f(0);
    for (var tap = 0u; tap < footprint.taps; tap++) {
        let offset = (f32(tap) + 0.5) / f32(footprint.taps) - 0.5;
        let location = virtualCoordinate(uv + footprint.axis * offset, metadata);
        // Resolve every tap: clamping the footprint to its center tile loses neighbors and fallback.
        color += sampleVirtualNode(image, imageFiltering, virtualResident(map, location),
                                   location, footprint.dx, footprint.dy);
    }
    return color / f32(footprint.taps);
}

fn direction(value: vec3f) -> vec3f {
    return value * inverseSqrt(max(dot(value, value), 1e-20));
}

fn eclipseVisibility(index: u32, position: vec3f) -> f32 {
    if !materialEclipses {
        return 1.0;
    }
    var visibility = 1.0;
    let count = select(materialPrimaryEclipses, materialOtherEclipses, index != 0u);
    for (var i = 0u; i < count; i++) {
        if index == 0u {
            if parameters.eclipses.shadows[i].falloffDepth.y > 0.0 {
                visibility *= eclipseAttenuation(parameters.eclipses.shadows[i].texGenS,
                    parameters.eclipses.shadows[i].texGenT, parameters.eclipses.shadows[i].falloffDepth, position);
            }
        } else {
            if parameters.additionalLights[index - 1u].eclipses.shadows[i].falloffDepth.y > 0.0 {
                visibility *= eclipseAttenuation(parameters.additionalLights[index - 1u].eclipses.shadows[i].texGenS,
                    parameters.additionalLights[index - 1u].eclipses.shadows[i].texGenT,
                    parameters.additionalLights[index - 1u].eclipses.shadows[i].falloffDepth, position);
            }
        }
    }
    return visibility;
}

fn ringVisibility(index: u32, position: vec3f,
                  ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> f32 {
    if !materialRings {
        return 1.0;
    }
    if index == 0u {
        if parameters.ringShadow.geometry.z == 0.0 {
            return 1.0;
        }
        return ringAttenuation((parameters.ringShadow.ringFromSpace * vec4f(position, 1)).xyz,
            parameters.ringShadow.geometry, parameters.ringShadow.light, ringMap, ringFiltering);
    }
    if parameters.additionalLights[index - 1u].rings.geometry.z == 0.0 {
        return 1.0;
    }
    return ringAttenuation((parameters.additionalLights[index - 1u].rings.ringFromSpace * vec4f(position, 1)).xyz,
        parameters.additionalLights[index - 1u].rings.geometry,
        parameters.additionalLights[index - 1u].rings.light, ringMap, ringFiltering);
}

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) normal: vec3f,
    @location(1) uv: vec2f,
    @location(2) positionView: vec3f,
    @location(3) color: vec4f,
    @location(4) positionModel: vec3f,
}

@vertex
fn vs(@location(0) position: vec3f,
      @location(1) normal: vec3f,
      @location(2) uv: vec2f,
      @location(3) color: vec4f,
      @location(4) billboard: vec4f) -> Vertex {
    var result: Vertex;
    var modelPosition = position;
    if meshMaps().z == 2u {
        modelPosition *= mix(parameters.effects.y, parameters.effects.z, uv.x);
    }
    var clip = parameters.clipFromModel * vec4f(modelPosition, 1);
    clip.z = 0.5 * (clip.z + clip.w);
    let positionView = (parameters.viewFromModel * vec4f(modelPosition, 1)).xyz;
    if billboard.w != 0.0 {
        var size = parameters.raster.z;
        if billboard.w == 2.0 {
            size = parameters.raster.w / max(length(positionView), 1e-20);
        }
        clip = vec4f(clip.xy + billboard.xy * billboard.z * size / parameters.raster.xy * clip.w, clip.zw);
    }
    result.position = clip;
    result.normal = (parameters.normalFromModel * vec4f(normal, 0)).xyz;
    result.uv = uv * parameters.uvTransform.xy + parameters.uvTransform.zw;
    result.positionView = positionView;
    result.positionModel = modelPosition;
    result.color = color;
    return result;
}

fn diffuseForLight(normal: vec3f, surfaceNormal: vec3f, light: vec3f, view: vec3f) -> vec2f {
    var diffuse = max(dot(normal, light), 0.0);
    if meshMaps().z == 4u {
        diffuse = 1.0;
    }
    let direct = diffuse;
    if meshMaps().z == 1u {
        let twilight = max(0.0, (dot(surfaceNormal, light) + parameters.effects.x) /
                                (1.0 + parameters.effects.x));
        diffuse = max(diffuse, twilight);
    }
    if materialLunar && parameters.emissiveColorLunar.w != 0.0 {
        let phase = degrees(acos(clamp(dot(view, light), -1.0, 1.0)));
        let limb = 1.0 + phase * (-0.019 + phase * (0.242e-3 - phase * 1.46e-6));
        diffuse = mix(diffuse, 2 * diffuse / (max(dot(normal, view), 0.001) + diffuse),
                      parameters.emissiveColorLunar.w * max(limb, 0.0));
    }
    return vec2f(diffuse, direct);
}

fn specularForLight(normal: vec3f, light: vec3f, view: vec3f) -> f32 {
    if !materialSpecular {
        return 0.0;
    }
    if parameters.specularColorPower.w == 0.0 {
        return 1.0;
    }
    return pow(max(dot(normal, direction(light + view)), 0.0), parameters.specularColorPower.w);
}

fn ringForLight(light: vec3f, view: vec3f, position: vec3f, opacity: f32) -> f32 {
    var intensity = 0.5 * (dot(light, view) + 1.0);
    if light.y * view.y < 0.0 {
        intensity *= 1.0 - opacity;
    }
    let ray = light / parameters.planetAxes.xyz;
    let origin = position / parameters.planetAxes.xyz;
    let alongRay = dot(origin, ray);
    let closestRadius = length(cross(origin, ray)) / length(ray);
    return intensity * select(1.0, clamp((closestRadius - 0.96) / 0.04, 0.0, 1.0), alongRay < 0.0);
}

@fragment
fn fs(vertex: Vertex) -> @location(0) vec4f {
    let surfaceNormal = direction(vertex.normal);
    var normal = surfaceNormal;
    let positionDx = dpdx(vertex.positionView);
    let positionDy = dpdy(vertex.positionView);
    let uvDx = dpdx(vertex.uv);
    let uvDy = dpdy(vertex.uv);
    if (meshMaps().x & 1u) != 0u {
        var sample = sampleMapped(normalTexture, normalFiltering, 1u, vertex.uv, uvDx, uvDy).xyz * 2 - 1;
        if (meshMaps().x & 16u) != 0u {
            let packed = sampleMapped(normalTexture, normalFiltering, 1u, vertex.uv, uvDx, uvDy).ag * 2 - 1;
            sample = vec3f(packed, sqrt(max(1.0 - dot(packed, packed), 0.0)));
        }
        let determinant = uvDx.x * uvDy.y - uvDx.y * uvDy.x;
        if abs(determinant) > 1e-12 {
            let tangent = (positionDx * uvDy.y - positionDy * uvDx.y) / determinant;
            let bitangent = (positionDy * uvDx.x - positionDx * uvDy.x) / determinant;
            let t = normalize(tangent - normal * dot(normal, tangent));
            let b = normalize(bitangent - normal * dot(normal, bitangent));
            normal = normalize(t * sample.x + b * sample.y + normal * sample.z);
        }
    }
    let light = normalize(parameters.lightDirectionAmbient.xyz);
    let view = direction(-vertex.positionView);
    let diffuse = diffuseForLight(normal, surfaceNormal, light, view);
    var directLight = diffuse.y * max(max(parameters.lightColor.r, parameters.lightColor.g), parameters.lightColor.b);
    var visibility = eclipseVisibility(0u, vertex.positionView) *
                     ringVisibility(0u, vertex.positionView,
                                    ringShadowTexture, ringShadowFiltering);
    var cloudVisibility = 1.0;
    if (meshMaps().x & 64u) != 0u {
        cloudVisibility = 1.0 - 0.75 * sampleMapped(cloudShadowTexture, cloudFiltering, 5u,
                            vertex.uv + vec2f(parameters.cloudShadow.x, 0), uvDx, uvDy).a;
        visibility *= cloudVisibility;
    }
    var illumination = parameters.lightColor.rgb * diffuse.x * visibility +
                       vec3f(parameters.lightDirectionAmbient.w);
    var base = sampleMapped(diffuseTexture, filtering, 0u, vertex.uv, uvDx, uvDy);
    if (meshMaps().x & 8u) != 0u {
        let overlay = sampleMapped(overlayTexture, overlayFiltering, 4u, vertex.uv, uvDx, uvDy);
        base = vec4f(mix(base.rgb, overlay.rgb, overlay.a), base.a);
    }
    let color = base * parameters.diffuseColor * vertex.color;
    if meshMaps().z == 6u {
        return color;
    }
    if meshMaps().z == 5u {
        return base * vertex.color;
    }
    if meshMaps().z == 3u {
        let mu = clamp(dot(normal, view), 0.0, 1.0);
        return vec4f(color.rgb * (vec3f(1) - (1.0 - mu) * vec3f(0.56, 0.61, 0.72)), color.a);
    }
    if meshMaps().z == 2u {
        let modelLight = normalize(parameters.lightModel.xyz);
        let eye = parameters.eyeModel.xyz;
        let modelView = direction(eye - vertex.positionModel);
        var ringLight = vec3f(parameters.lightDirectionAmbient.w) +
                        parameters.lightColor.rgb * ringForLight(modelLight, modelView, vertex.positionModel, base.a) *
                        visibility;
        for (var i = 0u; i < meshMaps().w; i++) {
            let source = normalize(parameters.additionalLights[i].modelDirection.xyz);
            ringLight += parameters.additionalLights[i].color.rgb *
                         ringForLight(source, modelView, vertex.positionModel, base.a) *
                         eclipseVisibility(i + 1u, vertex.positionView);
        }
        let ringDir = vertex.positionModel - eye;
        let a = dot(ringDir, ringDir);
        let b = dot(eye, ringDir);
        let c = dot(eye, eye) - parameters.planetAxes.w * parameters.planetAxes.w;
        let behind = b < 0.0 && a + b > 0.0 && b * b >= a * c;
        let drop = (parameters.effects.w > 0.0 && behind) ||
                   (parameters.effects.w < 0.0 && !behind);
        let atmosphere = atmosphereForView(vertex.positionView,
                                           ringShadowTexture, ringShadowFiltering);
        return vec4f(color.rgb * ringLight * atmosphere.transmission + atmosphere.light,
                      select(color.a, 0.0, drop));
    }
    var specular = parameters.specularColorPower.rgb;
    if (meshMaps().x & 2u) != 0u {
        specular *= sampleMapped(specularTexture, specularFiltering, 2u, vertex.uv, uvDx, uvDy).rgb;
    }
    if (meshMaps().x & 32u) != 0u {
        specular *= base.a;
    }
    var specularLight = parameters.lightColor.rgb * specular * specularForLight(normal, light, view) * visibility *
                        select(0.0, 1.0, diffuse.x > 0);
    for (var i = 0u; i < meshMaps().w; i++) {
        let extraLight = normalize(parameters.additionalLights[i].direction.xyz);
        let extraDiffuse = diffuseForLight(normal, surfaceNormal, extraLight, view);
        let extraColor = parameters.additionalLights[i].color.rgb;
        directLight += extraDiffuse.y * max(max(extraColor.r, extraColor.g), extraColor.b);
        let extraVisibility = eclipseVisibility(i + 1u, vertex.positionView) *
                              ringVisibility(i + 1u, vertex.positionView,
                                             ringShadowTexture, ringShadowFiltering) * cloudVisibility;
        illumination += extraColor * extraDiffuse.x * extraVisibility;
        specularLight += extraColor * specular * specularForLight(normal, extraLight, view) * extraVisibility *
                         select(0.0, 1.0, extraDiffuse.x > 0);
    }
    var emission = parameters.emissiveColorLunar.rgb;
    if (meshMaps().x & 4u) != 0u {
        emission *= sampleMapped(emissiveTexture, emissiveFiltering, 3u, vertex.uv, uvDx, uvDy).rgb;
    }
    if meshMaps().y != 0u {
        emission *= pow(clamp(1.0 - directLight, 0.0, 1.0), 4.0);
    }
    let alpha = select(color.a, parameters.diffuseColor.a * vertex.color.a,
                        (meshMaps().x & 32u) != 0u);
    let atmosphere = atmosphereForView(vertex.positionView,
                                       ringShadowTexture, ringShadowFiltering);
    return vec4f((color.rgb * illumination + specularLight + emission) * atmosphere.transmission +
                  atmosphere.light, alpha);
}
