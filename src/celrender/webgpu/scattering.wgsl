// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

struct EclipseShadow {
    texGenS: vec4f,
    texGenT: vec4f,
    falloffDepth: vec4f,
}

struct EclipseShadows {
    shadows: array<EclipseShadow, 4>,
}

fn eclipseAttenuation(texGenS: vec4f, texGenT: vec4f, falloffDepth: vec4f, position: vec3f) -> f32 {
    let point = vec4f(position, 1);
    let center = vec2f(dot(point, texGenS), dot(point, texGenT)) - vec2f(0.5);
    return 1.0 - clamp((2.0 * length(center) - 1.0) * falloffDepth.x, 0.0, falloffDepth.y);
}

struct RingShadowParameters {
    ringFromSpace: mat4x4f,
    geometry: vec4f,
    light: vec4f,
}

fn ringAttenuation(point: vec3f, geometry: vec4f, light: vec4f,
                   ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> f32 {
    if geometry.z == 0.0 || abs(light.y) < 1e-8 {
        return 1.0;
    }
    let distance = -point.y / light.y;
    let intersection = point + light.xyz * distance;
    let u = (length(intersection.xz) - geometry.x) / (geometry.y - geometry.x);
    let opacity = sampleRingTexture(ringMap, ringFiltering, vec2f(u, 0), geometry.w).a;
    return select(1.0, 1.0 - opacity, distance > 1e-6 && u >= 0.0 && u <= 1.0);
}

struct AdditionalLight {
    direction: vec4f,
    color: vec4f,
    modelDirection: vec4f,
    eclipses: EclipseShadows,
    rings: RingShadowParameters,
}

struct ScatteringParameters {
    atmosphereFromView: mat4x4f,
    radiusScaleHeights: vec4f,
    mieRayleigh: vec4f,
    absorptionPhase: vec4f,
    lightDirection: vec4f,
    lightColor: vec4f,
    integration: vec4f,
    eclipses: EclipseShadows,
    rings: RingShadowParameters,
    additionalLights: array<AdditionalLight, 7>,
}

struct ScatteringResult {
    transmission: vec3f,
    light: vec3f,
}

// Read uniforms directly: passing their light arrays by value causes expensive per-fragment copies.
fn atmosphereShadowVisibility(index: u32, position: vec3f,
                              ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> f32 {
    var visibility = 1.0;
    for (var i = 0u; i < 4u; i++) {
        if index == 0u {
            if parameters.atmosphere.eclipses.shadows[i].falloffDepth.y > 0.0 {
                visibility *= eclipseAttenuation(parameters.atmosphere.eclipses.shadows[i].texGenS,
                    parameters.atmosphere.eclipses.shadows[i].texGenT,
                    parameters.atmosphere.eclipses.shadows[i].falloffDepth, position);
            }
        } else {
            if parameters.atmosphere.additionalLights[index - 1u].eclipses.shadows[i].falloffDepth.y > 0.0 {
                visibility *= eclipseAttenuation(parameters.atmosphere.additionalLights[index - 1u].eclipses.shadows[i].texGenS,
                    parameters.atmosphere.additionalLights[index - 1u].eclipses.shadows[i].texGenT,
                    parameters.atmosphere.additionalLights[index - 1u].eclipses.shadows[i].falloffDepth, position);
            }
        }
    }
    if index == 0u {
        if parameters.atmosphere.rings.geometry.z != 0.0 {
            visibility *= ringAttenuation((parameters.atmosphere.rings.ringFromSpace * vec4f(position, 1)).xyz,
                parameters.atmosphere.rings.geometry, parameters.atmosphere.rings.light, ringMap, ringFiltering);
        }
    } else {
        if parameters.atmosphere.additionalLights[index - 1u].rings.geometry.z != 0.0 {
            visibility *= ringAttenuation(
                (parameters.atmosphere.additionalLights[index - 1u].rings.ringFromSpace * vec4f(position, 1)).xyz,
                parameters.atmosphere.additionalLights[index - 1u].rings.geometry,
                parameters.atmosphere.additionalLights[index - 1u].rings.light, ringMap, ringFiltering);
        }
    }
    return visibility;
}

fn chapmanToSpace(radius: f32, cosine: f32) -> vec2f {
    let inverseScaleHeight = parameters.atmosphere.radiusScaleHeights.zw;
    let mu = clamp(cosine, -1.0, 1.0);
    let x = radius * inverseScaleHeight;
    let density = exp(min((parameters.atmosphere.radiusScaleHeights.y - radius) * inverseScaleHeight, vec2f(0)));
    let grazing = sqrt(1.5707963267948966 * x);
    if mu >= 0.0 {
        return (density / inverseScaleHeight) * grazing / ((grazing - 1.0) * mu + 1.0);
    }
    let sinZenith = sqrt(max(1e-8, 1.0 - mu * mu));
    let tangentDensity = exp(min((parameters.atmosphere.radiusScaleHeights.y - radius * sinZenith) *
                                 inverseScaleHeight, vec2f(0)));
    let upward = (density / inverseScaleHeight) * grazing /
                 ((grazing - 1.0) * (-mu) + 1.0);
    return max((2.0 * tangentDensity / inverseScaleHeight) *
                sqrt(1.5707963267948966 * x * sinZenith) - upward, vec2f(0));
}

fn integrateAtmosphereLight(eye: vec3f, endpoint: vec3f,
                            lightDirection: vec3f, lightColor: vec3f,
                            index: u32,
                            ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> ScatteringResult {
    var result = ScatteringResult(vec3f(1), vec3f(0));
    if parameters.atmosphere.radiusScaleHeights.x == 0.0 {
        return result;
    }
    let delta = endpoint - eye;
    let distance = length(delta);
    if distance < 1e-8 {
        return result;
    }
    let viewDirection = delta / distance;
    let projection = dot(eye, viewDirection);
    let outer = parameters.atmosphere.radiusScaleHeights.x;
    let impact = cross(eye, viewDirection);
    let discriminant = outer * outer - dot(impact, impact);
    if discriminant <= 0.0 {
        return result;
    }
    let root = sqrt(discriminant);
    let enter = max(0.0, -projection - root);
    var leave = min(distance, -projection + root);
    let planet = parameters.atmosphere.radiusScaleHeights.y;
    let surfaceDiscriminant = planet * planet - dot(impact, impact);
    if surfaceDiscriminant > 0.0 {
        let surfaceDistance = -projection - sqrt(surfaceDiscriminant);
        if surfaceDistance >= 0.0 {
            leave = min(leave, surfaceDistance);
        }
    }
    if leave <= enter {
        return result;
    }
    let segmentCount = u32(parameters.atmosphere.integration.x);
    let stepLength = (leave - enter) / f32(segmentCount);
    let step = viewDirection * stepLength;
    var segmentStart = eye + enter * viewDirection;
    let inverseScaleHeight = parameters.atmosphere.radiusScaleHeights.zw;
    let mieExtinction = vec3f(parameters.atmosphere.mieRayleigh.x);
    let rayleighExtinction = parameters.atmosphere.mieRayleigh.yzw + parameters.atmosphere.absorptionPhase.xyz;
    let boundaryGrazing = sqrt(1.5707963267948966 * outer * inverseScaleHeight);
    let boundaryDensity = exp(min((planet - outer) * inverseScaleHeight, vec2f(0)));
    let boundaryScale = boundaryDensity * boundaryGrazing / inverseScaleHeight;
    let shadowAngularWidth = min(0.2, sqrt(2.0 / (planet * inverseScaleHeight.x)));
    let shadowWidth = (outer + planet) * 0.5 * shadowAngularWidth;
    let light = normalize(lightDirection);
    var depth = vec2f(0);
    var mieLight = vec3f(0);
    var rayleighLight = vec3f(0);
    var startRadiusSq = dot(segmentStart, segmentStart);
    var startProjection = dot(segmentStart, viewDirection);
    var startRadius = max(sqrt(startRadiusSq), 1e-6);
    var startMu = startProjection / startRadius;
    var cachedColumn = vec2f(0);
    var cachedInward = false;
    var columnValid = false;
    for (var i = 0u; i < segmentCount; i++) {
        let endProjection = startProjection + stepLength;
        let endRadiusSq = max(1e-12, startRadiusSq +
                               stepLength * (2.0 * startProjection + stepLength));
        let endRadius = sqrt(endRadiusSq);
        let endMu = endProjection / endRadius;
        let inward = endRadiusSq < startRadiusSq;
        var startColumn: vec2f;
        if columnValid && inward == cachedInward {
            startColumn = cachedColumn;
        } else {
            startColumn = chapmanToSpace(startRadius, select(startMu, -startMu, inward));
        }
        let endColumn = chapmanToSpace(endRadius, select(endMu, -endMu, inward));
        let segmentDepth = max(select(startColumn - endColumn, endColumn - startColumn, inward), vec2f(0));
        cachedColumn = endColumn;
        cachedInward = inward;
        columnValid = true;
        let point = segmentStart + 0.5 * step;
        let radiusSq = dot(point, point);
        let rq = dot(point, light);
        let horizonDistance = sqrt(max(0.0, radiusSq - planet * planet));
        let sunVisibility = smoothstep(-shadowWidth, shadowWidth, rq + horizonDistance) *
                            atmosphereShadowVisibility(index, point, ringMap, ringFiltering);
        if sunVisibility > 0.0 {
            let d = sqrt(max(rq * rq - radiusSq + outer * outer, 0.0));
            let radius = max(sqrt(radiusSq), 1e-6);
            let boundaryMu = clamp(d / outer, 0.0, 1.0);
            let sunColumn = chapmanToSpace(radius, rq / radius);
            let sunDepth = max(sunColumn - boundaryScale /
                               ((boundaryGrazing - 1.0) * boundaryMu + 1.0), vec2f(0));
            let transmittance = exp(-mieExtinction * (depth.x + sunDepth.x) -
                                    rayleighExtinction * (depth.y + sunDepth.y));
            let tau = mieExtinction * segmentDepth.x + rayleighExtinction * segmentDepth.y;
            let thick = (vec3f(1) - exp(-tau)) / max(tau, vec3f(1e-18));
            let thin = vec3f(1) - tau * 0.5 + tau * tau / 6.0;
            let integral = select(thick, thin, tau < vec3f(1e-3));
            mieLight += transmittance * (segmentDepth.x * integral * sunVisibility);
            rayleighLight += transmittance * (segmentDepth.y * integral * sunVisibility);
        }
        depth += segmentDepth;
        segmentStart += step;
        startRadiusSq = endRadiusSq;
        startProjection = endProjection;
        startRadius = endRadius;
        startMu = endMu;
    }
    let cosTheta = dot(-viewDirection, light);
    let k = parameters.atmosphere.absorptionPhase.w;
    let phaseMie = (1.0 - k * k) / ((1.0 + k * cosTheta) * (1.0 + k * cosTheta));
    let phaseRayleigh = 0.75 * (1.0 + cosTheta * cosTheta);
    result.transmission = exp(-mieExtinction * depth.x - rayleighExtinction * depth.y);
    result.light = lightColor * (phaseRayleigh * parameters.atmosphere.mieRayleigh.yzw * rayleighLight +
                                 phaseMie * parameters.atmosphere.mieRayleigh.x * mieLight);
    return result;
}

fn integrateAtmosphere(eye: vec3f, endpoint: vec3f,
                       ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> ScatteringResult {
    var result = integrateAtmosphereLight(eye, endpoint, parameters.atmosphere.lightDirection.xyz,
                                          parameters.atmosphere.lightColor.rgb,
                                          0u, ringMap, ringFiltering);
    if parameters.atmosphere.radiusScaleHeights.x != 0.0 {
        for (var i = 0u; i < u32(parameters.atmosphere.integration.y); i++) {
            result.light += integrateAtmosphereLight(eye, endpoint, parameters.atmosphere.additionalLights[i].direction.xyz,
                parameters.atmosphere.additionalLights[i].color.rgb, i + 1u, ringMap, ringFiltering).light;
        }
    }
    return result;
}

fn atmosphereForView(positionView: vec3f,
                     ringMap: texture_2d_array<f32>, ringFiltering: sampler) -> ScatteringResult {
    let eye = (parameters.atmosphere.atmosphereFromView * vec4f(0, 0, 0, 1)).xyz;
    let endpoint = (parameters.atmosphere.atmosphereFromView * vec4f(positionView, 1)).xyz;
    return integrateAtmosphere(eye, endpoint, ringMap, ringFiltering);
}
