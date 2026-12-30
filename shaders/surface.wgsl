// SPDX-License-Identifier: GPL-2.0-or-later

struct Eclipse {
    s: vec4f,
    t: vec4f,
    geometry: vec4f,
    source: vec4f,
}

struct Environment {
    radii: vec4f,
    mie: vec4f,
    rayleigh: vec4f,
    mieExtinction: vec4f,
    extinction: vec4f,
    ringPlane: vec4f,
    ringCenter: vec4f,
    ringScale: vec4f,
    ringLOD: vec4f,
}

struct Surface {
    modelView: mat4x4f,
    atmosphereScale: mat3x3f,
    modelUnitsPerRadius: vec3f,
    mvp: mat4x4f,
    ambient: vec4f,
    eye: vec4f,
    direction: array<vec4f, 4>,
    diffuse: array<vec4f, 4>,
    specular: array<vec4f, 4>,
    halfVector: array<vec4f, 4>,
    uv: array<vec4f, 6>,
    meshWeights: vec2f,
    exposure: f32,
    shininess: f32,
    nightScale: f32,
    emissionScale: f32,
    eclipseLinear: f32,
    cloudOffset: f32,
    atmosphereOrigin: vec3f,
    cloudHorizon: f32,
    // ENVIRONMENT
    // ECLIPSE_ROWS
    // TERRAIN
    // REGIONS
    // NODE
    // SHADOW_MATRIX
}

@group(0) @binding(0) var tex0: texture_2d<f32>;
@group(0) @binding(1) var tex1: texture_2d<f32>;
@group(0) @binding(2) var tex2: texture_2d<f32>;
@group(0) @binding(3) var tex3: texture_2d<f32>;
@group(0) @binding(4) var tex4: texture_2d<f32>;
@group(0) @binding(5) var tex5: texture_2d<f32>;
@group(0) @binding(6) var tex6: texture_2d<f32>;
@group(0) @binding(16) var<uniform> p: Surface;
@group(0) @binding(7) var sampler0: sampler;
@group(0) @binding(8) var sampler1: sampler;
@group(0) @binding(9) var sampler2: sampler;
@group(0) @binding(10) var sampler3: sampler;
@group(0) @binding(11) var sampler4: sampler;
@group(0) @binding(12) var sampler5: sampler;
@group(0) @binding(13) var sampler6: sampler;

struct Vertex {
    @builtin(position) clip: vec4f,
    @location(0) @interpolate(perspective, centroid) normal: vec3f,
    @location(1) tangent: vec3f,
    @location(2) uv01: vec4f,
    @location(3) uv23: vec4f,
    @location(4) uv45: vec4f,
    @location(5) cloudUV: vec2f,
    @location(6) ringUV: vec4f,
    // POSITION_INTERPOLATION
    @location(7) position: vec3f,
    @location(8) tint: vec4f,
    @location(9) clearance: vec4f,
    @location(10) groundUV: vec3f,
    // SHADOW_IO
    // REGION_IO
}

fn ringShadow(i: u32) -> bool {
    return (shadowBits & (4u << (8u * i))) != 0u;
}

fn ringProjection(pos: vec3f, i: u32) -> vec2f {
    let e = environment();
    let point = pos * e.ringScale.xyz;
    let L = p.direction[i].xyz;
    let distanceToRing = -(dot(point, e.ringPlane.xyz) + e.ringPlane.w) / dot(L, e.ringPlane.xyz);
    let projected = point + distanceToRing * L;
    return vec2f((length(projected - e.ringCenter.xyz) - e.ringCenter.w) * e.ringScale.w, distanceToRing);
}

fn transformUV(slot: u32, uv: vec2f) -> vec2f {
    var coord = p.uv[slot].xy + p.uv[slot].zw * uv;
    if clouds {
        coord.x += p.cloudOffset;
    }
    return coord;
}

fn vertex(pos: vec3f, offset: vec3f, normal: vec3f, uv: vec2f, tangent: vec3f) -> Vertex {
    var clip = p.mvp * vec4f(offset, 1);
    clip.z = 0.5 * (clip.z + clip.w);
    var ringUV = vec4f(0);
    for (var i = 0u; i < lightCount; i++) {
        if ringShadow(i) { ringUV[i] = ringProjection(pos, i).x; }
    }
    // Cloud shadows use a continuous map over the LOD sphere's theta/phi grid.
    var cloudUV = vec2f(1) - uv / vec2f(16384, 8192);
    cloudUV.x += p.cloudOffset;
    return Vertex(clip, normal, tangent,
                  vec4f(transformUV(0, uv), transformUV(1, uv)),
                  vec4f(transformUV(2, uv), transformUV(3, uv)),
                  vec4f(transformUV(4, uv), transformUV(5, uv)), cloudUV, ringUV, pos, vec4f(1), vec4f(0), vec3f(0)
                  // SHADOW_INIT
                  // REGION_INIT
                  );
}

const terrainPenumbra = 0.006;

fn shade(v: Vertex, shadowFactor: f32, base: vec4f, texel: vec4f, gloss: vec4f, night: vec4f,
         emissive: vec4f, overlay: vec4f, albedo: vec4f, cloudAlpha: f32, regional: vec4f) -> SceneLight {
    let N = normalize(v.normal);
    if shell {
        let rgb = atmosphere(N, normalize(p.eye.xyz - N), vec3f(0));
        if transmissionOnly { return SceneLight(vec4f(rgb, 1), vec4f(rgb, 1)); }
        return sceneLight(vec4f(rgb * p.exposure, 0));
    }
    var n = N;
    var radial = normalize(v.position);
    var position = radial;
    if displaced { position = v.position; }
    if displaced && mesh { position /= p.modelUnitsPerRadius; }
    let viewDir = normalize(p.eye.xyz - select(position, v.position, gltf && !displaced));
    if displaced && mesh {
        position = p.atmosphereOrigin + p.atmosphereScale * position;
        radial = normalize(position);
    }
    var eye = viewDir;
    let authored = regional.z;
    let derived = regional.w;
    let localNormal = vec3f(regional.xy, sqrt(max(0.0, 1.0 - dot(regional.xy, regional.xy))));
    var toTangent: mat3x3f;
    if bump {
        let T = normalize(v.tangent);
        let up = select(N, radial, regionalSlopes);
        toTangent = transpose(mat3x3f(T, -cross(up, T), up));
        eye = toTangent * eye;
        n = texel.xyz * 2.0 - 1.0;
        if compressed {
            let xy = texel.ag * 2.0 - 1.0;
            n = vec3f(xy, sqrt(max(0.0, 1.0 - dot(xy, xy))));
        }
        if regionalSlopes { n = mix(n, toTangent * N, derived); }
        if authored > 0.0 { n = localNormal; }
    } else if authored > 0.0 {
        var east = vec3f(radial.z, 0, -radial.x);
        east = select(vec3f(0, 0, -1), normalize(east), dot(east, east) > 0.0);
        n = mat3x3f(east, cross(east, radial), radial) * localNormal;
    }
    let NV = dot(n, normalize(eye));
    var diff = p.ambient.rgb;
    var indirect = vec3f(1);
    if gltf {
        indirect = base.rgb * ((1.0 - gloss.x) * gloss.z);
        diff *= indirect;
    }
    var spec = vec3f(0);
    var totalLight = 0.0;
    for (var i = 0u; i < lightCount; i++) {
        var L = p.direction[i].xyz;
        var facing = 1.0;
        if bump {
            L = toTangent * L;
            facing = saturate(L.z * 8.0);
            if regionalSlopes { facing = mix(facing, 1.0, derived); }
        } else if authored > 0.0 {
            facing = saturate(dot(radial, L) * 8.0);
        }
        let NL = select(max(0.0, dot(L, n)), 1.0, particleDiffuse);
        var cosine = NL;
        if p.eye.w != 0.0 {
            // McEwen lunar-Lambert phase law, as in surface_lighting.glsl.
            let phase = degrees(acos(clamp(dot(eye, L), -1.0, 1.0)));
            let limb = 1.0 + phase * (-0.019 + phase * (0.242e-3 - phase * 1.46e-6));
            cosine = mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), p.eye.w * max(limb, 0.0));
        }
        totalLight += select(NL, cosine, bump) * facing * p.direction[i].w;
        var direct = cosine * facing;
        if clouds {
            let twilight = max(0.0, (dot(N, p.direction[i].xyz) + p.cloudHorizon) / (1.0 + p.cloudHorizon));
            direct = select(twilight, max(direct, twilight), bump);
        }
        var shadow = visibility(i, v.position, false);
        let e = environment();
        if ringShadow(i) && (dot(v.position * e.ringScale.xyz, e.ringPlane.xyz) + e.ringPlane.w) *
                              dot(p.direction[i].xyz, e.ringPlane.xyz) <= 0.0 {
            shadow *= ringVisibility(v.ringUV[i], i);
        }
        if (cloudMask & (1u << i)) != 0u {
            shadow *= 1.0 - cloudAlpha * 0.75;
        }
        var beam = vec3f(1);
        let mu = dot(radial, p.direction[i].xyz);
        let radius = select(1.0, length(position), displaced);
        if (atmospheric && i == 0u) || (planetshine && i == 1u) {
            if (!clouds && !displaced) || e.radii.x >= radius {
                beam = solar(radius, mu);
            } else {
                let entry = radius * radius * mu * mu - (radius * radius - e.radii.x * e.radii.x);
                if mu < 0.0 && entry > 0.0 { beam = solar(e.radii.x, -sqrt(entry) / e.radii.x); }
            }
        }
        if i == 0u && !localShadow {
            direct *= shadowFactor;
            if !gltf && !(mesh && terrainView) { diff *= shadowFactor; }
        }
        if (multiple || bounce) && !clouds && (i == 0u || (planetshine && i == 1u)) {
            var sky = vec3f(0);
            if multiple { sky = ground(radius, mu) * p.diffuse[i].rgb; }
            if bounce {
                let groundLight = sky + max(mu, 0.0) * p.diffuse[i].rgb * beam;
                let groundView = 0.5 * (1.0 - clamp(dot(N, radial), -1.0, 1.0));
                let groundMap = albedo * select(1.0 - authored, derived, regionalSlopes);
                sky += groundView * (groundLight * groundMap.rgb - sky * groundMap.a);
            }
            if i == 0u { sky *= shadow; }
            diff += sky * indirect;
        }
        if terrain && (shadowBits & (8u << (8u * i))) != 0u {
            let weight = saturate(v.clearance.z / max(v.clearance.w, 1e-6));
            let horizon = smoothstep(vec2f(-terrainPenumbra), vec2f(terrainPenumbra), v.clearance.xy);
            let visibility = mix(horizon.x, horizon.y, weight);
            direct *= select(visibility, min(visibility, shadowFactor), localShadow && i == 0u);
        } else if localShadow && i == 0u {
            direct *= shadowFactor;
        }
        let illum = direct * shadow * beam;
        diff += illum * p.diffuse[i].rgb * gltfBRDF(n, eye, L, base.rgb, gloss.xy);
        if glossy {
            var H = p.halfVector[i].xyz;
            if bump {
                H = eye + L;
            }
            var highlight = 1.0;
            if p.shininess != 0.0 {
                highlight = pow(max(0.0, dot(n, normalize(H))), p.shininess);
            }
            spec += illum * highlight * p.specular[i].rgb;
        }
    }
    let color = select(mix(base.rgb, overlay.rgb, overlay.a), vec3f(1), gltf);
    var rgb = color * diff;
    var alpha = base.a * p.ambient.a * v.tint.a;
    if alphaGloss {
        rgb += base.a * v.tint.a * spec;
        alpha = p.ambient.a;
    } else {
        rgb += gloss.rgb * spec;
    }
    let darkness = saturate(1.0 - totalLight);
    let weight = darkness * darkness * darkness * darkness;
    if emission {
        rgb += night.rgb * (weight * p.nightScale) + emissive.rgb * p.emissionScale;
        if mesh { rgb += p.uv[5].rgb; }
    } else {
        rgb += night.rgb * weight + emissive.rgb;
        alpha += night.a * weight + emissive.a;
    }
    if star {
        rgb *= vec3f(1.0) - (1.0 - NV) * vec3f(0.56, 0.61, 0.72);
    }
    let hasShell = select(p.uv[4].w, p.cloudHorizon, terrain);
    if !displaced || hasShell == 0.0 || dot(position, position) <= environment().radii.x * environment().radii.x {
        rgb = atmosphere(position, viewDir, rgb);
    }
    let ambient = color * p.ambient.rgb;
    let display = mix(ambient, rgb, p.meshWeights.x) * p.exposure;
    let meter = mix(ambient, rgb, p.meshWeights.y) * p.exposure;
    return SceneLight(vec4f(display, alpha), vec4f(meter * physicalLightScale, alpha));
}
