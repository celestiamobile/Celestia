// SPDX-License-Identifier: GPL-2.0-or-later

fn gltfVertex(pos: vec3f, normal: vec3f, uv: vec2f, tangent: vec4f, color: vec4f,
              a: vec4f, b: vec4f, c: vec2f) -> Vertex {
    var v = vertex(pos, pos, normal, uv, tangent.xyz);
    let mask = u32(p.uv[3].x);
    v.uv01 = vec4f(select(uv, a.xy, (mask & 1u) != 0u), select(uv, a.zw, (mask & 2u) != 0u));
    v.uv23 = vec4f(select(uv, b.xy, (mask & 4u) != 0u), select(uv, b.zw, (mask & 8u) != 0u));
    v.uv45 = vec4f(select(uv, c, (mask & 16u) != 0u), tangent.w, 0);
    v.tint = color;
    return v;
}

fn mappedNormal(v: Vertex, n: vec3f, front: bool, texel: vec3f) -> vec3f {
    var t = v.tangent;
    var handedness = v.uv45.z;
    let dx = dpdx(v.uv23.xy);
    let dy = dpdy(v.uv23.xy);
    let tangent = dpdx(v.position) * dy.y - dpdy(v.position) * dx.y;
    if handedness == 0.0 {
        let det = sign(dx.x * dy.y - dx.y * dy.x);
        t = tangent * det;
        // Framebuffer Y runs opposite to GL's derivative axis.
        handedness = select(-det, det, front);
    }
    let scale = max(max(abs(t.x), abs(t.y)), abs(t.z));
    if scale == 0.0 { return n; }
    t /= scale;
    t -= n * dot(n, t);
    if dot(t, t) < 1e-12 { return n; }
    t = normalize(t);
    let m = (texel * 2.0 - 1.0) * vec3f(p.uv[1].zz, 1);
    return normalize(mat3x3f(t, cross(n, t) * handedness, n) * m);
}

fn gltfBRDF(n: vec3f, v: vec3f, l: vec3f, base: vec3f, mr: vec2f) -> vec3f {
    let nv = max(dot(n, v), 1e-5);
    let nl = max(dot(n, l), 0.0);
    if nl <= 0.0 { return vec3f(0); }
    let h = normalize(v + l);
    let nh = saturate(dot(n, h));
    let vh = saturate(dot(v, h));
    let a = max(mr.y * mr.y, 0.002);
    let a2 = a * a;
    let d = (1.0 - nh * nh) + nh * nh * a2;
    let distribution = a2 / (d * d);
    let smith = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2));
    let grazing = pow(1.0 - vh, 5.0);
    let dielectric = mix(0.04, 1.0, grazing);
    let f = mix(vec3f(dielectric), mix(base, vec3f(1), grazing), mr.x);
    return (1.0 - dielectric) * (1.0 - mr.x) * base + f * (distribution * smith);
}

fn gltfShade(input: Vertex, front: bool, albedo: vec4f, metalRough: vec4f, normal: vec4f,
             occlusion: vec4f, emissionMap: vec4f) -> SceneLight {
    let base = p.uv[0] * input.tint * albedo;
    let mr = p.uv[1].xy * metalRough.bg;
    let ao = mix(1.0, occlusion.r, p.uv[1].w);
    let light = p.uv[2].rgb * emissionMap.rgb;
    let blend = p.uv[3].y != 0.0;
    var n = input.normal;
    if animated {
        let face = cross(dpdy(input.position), dpdx(input.position));
        n = select(select(-face, face, front), n, dot(n, n) > 0.0);
    }
    n = normalize(n);
    if mapped { n = mappedNormal(input, n, front, normal.xyz); }
    // Local shadow filtering needs derivatives before alpha-mask discard.
    var shadow = 1.0;
    if localShadow { shadow = meshShadow(input, front); }
    if base.a < p.uv[2].w || (blend && base.a == 0.0) { discard; }
    let alpha = select(1.0, base.a, blend);
    if unlit { return sceneLight(vec4f((base.rgb + light) * p.emissionScale * p.exposure, alpha)); }
    if !localShadow { shadow = meshShadow(input, front); }
    var v = input;
    v.normal = select(-n, n, front);
    v.tint = vec4f(1);
    return shade(v, shadow, vec4f(base.rgb, alpha), vec4f(0), vec4f(mr, ao, 0), vec4f(0),
                 vec4f(light, 0), vec4f(0), vec4f(0), 0, vec4f(0));
}
