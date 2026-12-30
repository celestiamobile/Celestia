// SPDX-License-Identifier: GPL-2.0-or-later

fn columnAbove(r: f32, cosine: f32, terrain: bool) -> Column {
    let mu = clamp(cosine, -1.0, 1.0);
    let h = heights();
    let x = r * h;
    let density = exp(min((p.env.radii.y - r) * h, Column(0)));
    let grazing = sqrt(1.57079632679 * x);
    if terrain {
        let t = grazing * mu;
        let scale = 1.0 + (1.0 - 2.0 / 3.14159265359) * t;
        return density / h * grazing * scale / (t * scale + (1.0 - mu * mu));
    }
    let upward = density / h * grazing / ((grazing - 1.0) * abs(mu) + 1.0);
    if mu >= 0.0 { return upward; }
    let sine = sqrt(max(1.0e-8, 1.0 - mu * mu));
    let tangent = exp(min((p.env.radii.y - r * sine) * h, Column(0)));
    return max(2.0 * tangent / h * sqrt(1.57079632679 * x * sine) - upward, Column(0));
}

fn column(r: f32, mu: f32, terrain: bool) -> Column {
    let base = p.env.radii.y;
    if extendBelowDatum && r < base {
        let d = r * mu;
        let q = sqrt(d * d + (base - r) * (base + r));
        return (q - d) + columnAbove(base, q / base, terrain);
    }
    return columnAbove(r, mu, terrain);
}

fn signedColumn(r: f32, mu: f32, terrain: bool) -> Column {
    if mu >= 0.0 || r < p.env.radii.y { return column(r, mu, terrain); }
    let tangent = r * sqrt(max(0.0, 1.0 - mu * mu));
    return 2.0 * column(tangent, 0.0, terrain) - column(r, -mu, terrain);
}

fn viewColumn(r: f32, mu: f32) -> Column {
    if atmospheric || terrainView { return signedColumn(r, mu, terrainView); }
    return column(r, mu, false);
}

fn sunColumn(r: f32, mu: f32, solid: f32) -> Column {
    if solid < p.env.radii.y { return signedColumn(r, mu, false); }
    return column(r, mu, false);
}

fn airUV(r: f32, mu: f32) -> vec2f {
    let h = (r - p.env.radii.y) / (p.env.radii.x - p.env.radii.y);
    return vec2f(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), sqrt(saturate(h)));
}

fn ground(r: f32, mu: f32) -> vec3f {
    return table(vec2f(airUV(r, mu).x * (lutSize - 1.0) + 0.5, tableSize().y - 0.5)).rgb;
}

fn shadowWidth() -> f32 {
    return 0.5 * (p.env.radii.x + p.env.radii.y) * min(0.2, sqrt(2.0 / (p.env.radii.y * p.env.mie.w)));
}

fn sunlight(rr: f32, d: f32, solid: f32) -> f32 {
    let width = shadowWidth();
    return smoothstep(-width, width, d + sqrt(max(0.0, rr - solid * solid)));
}

fn solar(r: f32, mu: f32) -> vec3f {
    let base = p.env.radii.y;
    if multiple && (solarLutOnly || (r >= base && (p.env.radii.z == base ||
        r * mu + sqrt(max(0.0, r * r - base * base)) >= shadowWidth()))) {
        return table(airUV(r, mu) * (tableSize().x - 1.0) + 0.5).rgb;
    }
    let visible = sunlight(r * r, r * mu, p.env.radii.z);
    if visible == 0.0 { return vec3f(0); }
    let top = p.env.radii.x;
    let topMu = sqrt(max(0.0, top * top - r * r * (1.0 - mu * mu))) / top;
    let depth = max(sunColumn(r, mu, p.env.radii.z) - column(top, topMu, false), Column(0));
    return visible * exp(-opticalDepth(depth));
}

fn airVisibility(i: u32, pos: vec3f) -> vec3f {
    var point = pos;
    if mesh && displaced {
        // WGSL has no matrix inverse. The ellipsoid scale is symmetric.
        let m = p.atmosphereScale;
        let cofactors = mat3x3f(cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]));
        point = (cofactors * (pos - p.atmosphereOrigin)) * p.modelUnitsPerRadius / determinant(m);
    }
    var tr = visibility(i, point, true);
    if i == 0u && ringShadow(i) {
        let ring = ringProjection(point, i);
        if ring.y >= 0.0 { tr *= ringVisibility(ring.x, i); }
    }
    return tr;
}

struct Air {
    transmission: vec3f,
    radiance: vec3f,
}

fn scatterLight(i: u32, pos: vec3f, eye: vec3f, start: vec3f, finish: vec3f) -> Air {
    let L = p.direction[i].xyz;
    let color = vec3f(p.diffuse[i].w, p.specular[i].w, p.halfVector[i].w);
    let cosine = dot(eye, L);
    let k = p.env.mieExtinction.w;
    let phase = 1.0 + k * cosine;
    let miePhase = (1.0 - k * k) / (phase * phase);
    let rayleighPhase = 0.75 * (1.0 + cosine * cosine);
    var rayleigh = vec3f(0);
    var mie = vec3f(0);
    var indirect = vec3f(0);
    var tr = vec3f(1);
    let dist = length(finish - start);
    let segments = p.env.radii.w;
    let origin = dot(start, -eye);
    var projection = origin;
    var rr = dot(start, start);
    var r = sqrt(rr);
    let top = p.env.radii.x;
    if multiple {
        let airShadows = (shadowBits & (7u << (8u * i))) != 0u;
        let thickness = top - p.env.radii.y;
        let invH = min(p.env.mie.w, p.env.rayleigh.w);
        let impact = max(0.0, rr - projection * projection);
        var last = column(r, abs(projection / r), terrainView);
        var chord = Column(0);
        var end = dot(finish, -eye);
        if projection < 0.0 && end > 0.0 {
            chord = 2.0 * column(sqrt(impact), 0.0, terrainView);
            let tau = opticalDepth(0.5 * chord - last);
            let limit = max(9.0, thickness * invH);
            end *= 1.0 - smoothstep(0.75 * limit, 1.25 * limit, min(tau.r, min(tau.g, tau.b)));
        }
        let bias = clamp((r - sqrt(impact + end * end)) / thickness, -1.0, 1.0);
        let vertical = opticalDepth(1.0 / heights());
        let incidence = min(dot(pos, L), dot(pos, eye));
        let cutoff = max(0.25, max(vertical.r, max(vertical.g, vertical.b)));
        let thin = select(0.0, smoothstep(cutoff, 1.5 * cutoff, incidence),
                          i == 0u && !shell && !airShadows && segments <= 3.0);
        let elevation = dot(start, L);
        let thick = min(1.0, vertical.g);
        let inward = 1.5 * mix(1.0, max(0.0, dot(pos, eye)), thick);
        let twilight = sqrt(thickness * p.env.radii.y);
        let day = (1.0 - thick) * smoothstep(-twilight, 0.0, elevation);
        let spacing = bias * select(vec2f(1.0 - 0.5 * day, thick + 2.0 * day), vec2f(1.0 + inward, -2.0), bias > 0.0);
        let sampleOrigin = mix(origin, end, thin);
        let tangentSun = elevation + origin * cosine;
        let density = vertical.g * exp(-max(0.0, r - p.env.radii.y) * invH);
        let dense = select(0.0, smoothstep(2.0, 4.0, -bias * density) * smoothstep(-1.5 * twilight, -twilight, elevation),
                           shell && !airShadows && segments == 3.0);
        let path = thickness / max(thickness, dist);
        let split = min(1.0, sqrt(1.5 * path * sqrt(path) / max(1.0, density)) / (thickness * invH));
        let steps = select(select(i32(segments), 1, thin == 1.0), 2, dense == 1.0);
        for (var j = 0; j < steps; j++) {
            let t = f32(j + 1) / segments;
            let u = mix(t + (spacing.x + spacing.y * t) * t * (1.0 - t), select(1.0, split, j == 0), dense);
            let next = mix(sampleOrigin, end, u);
            let radius = sqrt(impact + next * next);
            let current = column(radius, abs(next / radius), terrainView);
            let depth = select(abs(last - current), max(chord - last - current, Column(0)), projection < 0.0 && next > 0.0);
            last = current;
            let tau = opticalDepth(depth);
            let a = (tau.g + (radius - r) * invH * mix(1.0, 1.442695, thin)) * (1.0 + dense / 3.0);
            let sampleD = mix(projection, next, 0.5 - 0.5 * a / (2.0 + sqrt(16.0 + a * a)));
            let localR = sqrt(impact + sampleD * sampleD);
            let mu = (tangentSun - sampleD * cosine) / localR;
            let psi = table(airUV(localR, mu) * (lutSize - 1.0) + vec2f(0.5, tableSize().x + 0.5));
            let segment = exp(-tau);
            let integral = max(1.0 - 0.5 * tau, (1.0 - segment) / max(tau, vec3f(1.0e-3)));
            let weight = airVisibility(i, start - (sampleD - origin) * eye) * tr * integral;
            tr *= segment;
            let layers = vec2f(depth);
            let scattering = p.env.mie.xyz * layers.x + p.env.rayleigh.xyz * layers.y;
            indirect += psi.rgb * mix(1.0, miePhase, psi.a) * scattering * weight;
            let direct = solar(localR, mu) * weight;
            mie += direct * layers.x;
            rayleigh += direct * layers.y;
            r = radius;
            projection = next;
        }
    } else {
        let delta = (finish - start) / segments;
        let stepLength = dist / segments;
        var point = start;
        var depth = Column(0);
        let grazing = sqrt(1.57079632679 * top * heights());
        let boundary = boundaryDensity() / heights() * grazing;
        // The single-scattering integral uses the datum even when direct planetshine sees lower terrain.
        let solid = select(p.env.radii.y, p.env.radii.z, atmospheric);
        var previousSign = 0.0;
        var previousColumn = Column(0);
        for (var j = 0; j < i32(segments); j++) {
            let next = projection + stepLength;
            let nextSq = max(1.0e-12, rr + stepLength * (2.0 * projection + stepLength));
            let radius = sqrt(nextSq);
            let signView = select(1.0, -1.0, nextSq < rr);
            var first = previousColumn;
            if signView != previousSign {
                first = viewColumn(r, signView * projection / r);
            }
            let last = viewColumn(radius, signView * next / radius);
            previousSign = signView;
            previousColumn = last;
            let span = max(signView * (first - last), Column(0));
            let mid = point + delta * 0.5;
            let rq = dot(mid, L);
            let sampleSq = dot(mid, mid);
            let visible = sunlight(sampleSq, rq, solid) * airVisibility(i, mid);
            if any(visible > vec3f(0)) {
                let localR = sqrt(sampleSq);
                let mu = saturate(sqrt(max(rq * rq - (sampleSq - top * top), 0.0)) / top);
                let sun = max(sunColumn(localR, rq / localR, solid) - boundary / ((grazing - 1.0) * mu + 1.0), Column(0));
                let tau = opticalDepth(span);
                let thin = 1.0 - tau * 0.5 + tau * tau / 6.0;
                let transmission = exp(-opticalDepth(depth + sun));
                let layers = vec2f(span);
                if separateHeights {
                    let integral = select((1.0 - exp(-tau)) / max(tau, vec3f(1.0e-18)), thin, tau < vec3f(1.0e-3));
                    let direct = transmission * integral * visible;
                    mie += direct * layers.x;
                    rayleigh += direct * layers.y;
                } else {
                    // As in single_scattering.glsl, cancel the shared span against tau.
                    let integral = select((1.0 - exp(-tau)) / max(p.env.extinction.xyz, vec3f(1.0e-18)),
                                          thin * layers.x, tau < vec3f(1.0e-3));
                    mie += transmission * visible * integral;
                    rayleigh = mie;
                }
            }
            depth += span;
            point += delta;
            rr = nextSq;
            r = radius;
            projection = next;
        }
        tr = exp(-opticalDepth(depth));
    }
    let light = rayleighPhase * p.env.rayleigh.xyz * rayleigh + miePhase * p.env.mie.xyz * mie + indirect;
    return Air(tr, select(1.0, 0.25, atmospheric || i != 0u) * color * light);
}

fn atmosphere(pos: vec3f, viewDir: vec3f, rgb: vec3f) -> vec3f {
    var eye = viewDir;
    var origin = p.eye.xyz;
    if mesh && displaced {
        origin = p.atmosphereOrigin + p.atmosphereScale * origin;
        eye = normalize(p.atmosphereScale * eye);
        if dot(origin, origin) > 10000.0 { origin = pos + 100.0 * eye; }
    }
    if clouds && atmospheric && p.env.radii.x <= 1.0 && dot(origin, origin) >= 1.0 { return rgb; }
    let rq = dot(origin, eye);
    let qq = dot(origin, origin) - p.env.radii.x * p.env.radii.x;
    let distanceToEdge = sqrt(max(0.0, rq * rq - qq));
    let start = origin + min(0.0, -rq + distanceToEdge) * eye;
    if transmissionOnly {
        let r = max(length(start), 1.0e-6);
        let endR = max(length(pos), 1.0e-6);
        let a = viewColumn(r, dot(start, -eye) / r);
        let b = viewColumn(endR, dot(pos, -eye) / endR);
        return exp(-opticalDepth(max(a - b, Column(0))));
    }
    var finish = pos;
    if (displaced || (clouds && atmospheric)) && dot(pos, pos) > p.env.radii.x * p.env.radii.x {
        finish = select(origin - max(0.0, rq + distanceToEdge) * eye, start, dot(pos, eye) >= 0.0);
    }
    let radial = select(pos, normalize(pos), displaced);
    let sun = scatterLight(0u, radial, eye, start, finish);
    var result = rgb * sun.transmission + sun.radiance;
    if planetshine {
        let reflected = max(p.diffuse[1].w, max(p.specular[1].w, p.halfVector[1].w));
        let direct = max(sun.radiance.r, max(sun.radiance.g, sun.radiance.b));
        let weight = 1.0 - smoothstep(32.0, 64.0, direct / max(reflected, 1.0e-30));
        if weight > 0.0 { result += weight * scatterLight(1u, radial, eye, start, finish).radiance; }
    }
    return result;
}
