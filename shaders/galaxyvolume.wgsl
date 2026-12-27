// SPDX-License-Identifier: GPL-2.0-or-later
struct GalaxyVolume {
    projectionMatrix: mat4x4f,
    eyeToGalaxy: mat3x3f,
    galaxyToEye: mat3x3f,
    reprojection: mat3x3f,
    screenRect: vec4f,
    viewport: vec4f,
    spheroidSigma: array<vec4f, 2>,
    spheroidCoefficients: array<vec4f, 2>,
    diskScaleHeights: vec3f,
    patternPhase: f32,
    volumeBounds: vec3f,
    pixelAngle: f32,
    volumeSize: vec3f,
    logicalPixelArea: f32,
    eyeCenter: vec3f,
    radianceScale: f32,
    catalogCenter: vec3f,
    catalogScale: f32,
    cameraGalaxy: vec3f,
    planeDistance: f32,
    pointFlux: vec3f,
    pointSigma: f32,
    projectionScale: vec2f,
    projectionOffset: vec2f,
    rayCenter: vec2f,
    pointCenter: vec2f,
    clusterFractions: vec2f,
    halfResUvScale: vec2f,
    halfResUvMax: vec2f,
    halfResBorder: vec2f,
    volumeWeight: f32,
    clusterWeight: f32,
    cameraExposure: f32,
    renderMode: i32,
    samplingGrid: i32,
    maxSteps: i32,
    planeOrigin: i32,
    separableDisk: i32,
    analyticElliptical: i32,
    targetHeight: f32,
}
@group(0) @binding(0) var galaxyVolume: texture_3d<f32>;
@group(0) @binding(1) var galaxySurface: texture_2d<f32>;
@group(0) @binding(2) var dustNoise: texture_3d<f32>;
@group(0) @binding(3) var<uniform> g: GalaxyVolume;
@group(0) @binding(4) var surfaceSampler: sampler;
@group(0) @binding(5) var noiseSampler: sampler;
@group(0) @binding(6) var volumeSampler: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) @interpolate(flat) center: vec2f,
    @location(1) @interpolate(flat) flux: vec3f,
    @location(2) @interpolate(flat) sigma: f32,
}

fn screenPosition(pos: vec2f, rect: vec4f) -> vec4f {
    return vec4f(mix(rect.xy, rect.zw, pos * 0.5 + 0.5), 0, 1);
}

fn displayLight(radiance: vec3f) -> SceneLight {
    var color = min(radiance * g.cameraExposure, vec3f(65504));
    if convertToSRGB {
        color = select(12.92 * color, 1.055 * pow(max(color, vec3f(0)), vec3f(1.0 / 2.4)) - 0.055,
                       color >= vec3f(0.0031308));
    }
    return SceneLight(vec4f(color, 1), vec4f(min(radiance * (g.cameraExposure * physicalLightScale), vec3f(65504)), 1));
}

fn fieldLight(pixel: vec2f) -> SceneLight {
    let ndc = 2.0 * (pixel - g.viewport.xy) / g.viewport.zw - 1.0;
    let q = g.reprojection * vec3f(ndc, 1);
    let uv = min(g.halfResBorder + (0.5 * q.xy / q.z + 0.5) * g.halfResUvScale, g.halfResUvMax);
    var scale = g.radianceScale * g.logicalPixelArea;
    if !surfaceBrightness {
        scale /= q.z * q.z * q.z;
    }
    return displayLight(textureSampleLevel(galaxySurface, surfaceSampler, vec2f(uv.x, 1.0 - uv.y), 0.0).rgb * scale);
}
