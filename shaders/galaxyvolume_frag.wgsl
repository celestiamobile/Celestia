// SPDX-License-Identifier: GPL-2.0-or-later
const extinctionColor = vec3f(0.76, 1.0, 1.34);

fn galaxyDensity(p: vec3f, mipLevel: f32, invVerticalNorm: vec3f, integrateBulge: bool) -> vec4f {
    if (g.separableDisk == 0) {
        return sampleVolume(p / (2.0 * g.volumeBounds) + 0.5, mipLevel);
    }
    let r2 = dot(p, p);
    var bulge: f32 = 0.0;
    if (!integrateBulge && r2 < g.volumeBounds.y * g.volumeBounds.y) {
        for (var i: i32 = 0; i < 2; i++) {
            let sigma = g.spheroidSigma[i];
            bulge += dot(g.spheroidCoefficients[i], exp(-0.5 * r2 / (sigma * sigma)));
        }
    }
    let absY = abs(p.y);
    if (absY > 12.0 * g.diskScaleHeights.x) {
        return vec4f(vec3f(1.22, 1.0, 0.76) * bulge, 0.0);
    }

    var column: vec4f = textureSampleLevel(galaxySurface, surfaceSampler, p.xz / (2.0 * g.volumeBounds.xz) + 0.5, mipLevel);
    // Coarse mip levels can spread light to the ray cylinder's edge.
    column *= 1.0 - smoothstep(0.92, 1.0, length(p.xz) / g.volumeBounds.x);
    column *= 1.0 - smoothstep(8.0, 12.0, absY / g.diskScaleHeights.x);
    if (dot(column, vec4f(1.0)) <= 1.0e-6) {
        return vec4f(vec3f(1.22, 1.0, 0.76) * bulge, 0.0);
    }

    // Shift whole dust columns so the lanes wander without changing their integrated depth.
    let resolved = 1.0 - smoothstep(0.5, 2.5, mipLevel);
    // Ray steps diverge across pixels, so implicit texture derivatives are undefined.
    let cloudOffset = g.patternPhase * vec3f(0.73, 0.41, 0.59);
    let cloudHeight = textureSampleLevel(dustNoise, noiseSampler, vec3f(p.xz * 5.0, dot(p.xz, vec2f(2.7, -1.9))) + cloudOffset, 0.0).r;
    let dustY = p.y - g.diskScaleHeights.z * resolved * 7.0 * (cloudHeight - 0.5);
    let e = exp(-vec3f(absY, absY, abs(dustY)) / g.diskScaleHeights);
    let sech2 = (4.0 * e / ((1.0 + e) * (1.0 + e))) * invVerticalNorm;
    // Break up repeated noise tiles along the bar without changing the dust midplane.
    let coarseOffset = cloudOffset + (cloudHeight - 0.5) * vec3f(0.65, -0.35, 0.8);
    let cloudCoarse = textureSampleLevel(dustNoise, noiseSampler, p * vec3f(10.0, 24.0, 10.0) + coarseOffset, 0.0).r;
    let fineOffset = vec3f(cloudHeight, cloudCoarse, cloudHeight - cloudCoarse);
    var cloudFine: f32 = cloudCoarse;
    if (mipLevel < 2.2) { cloudFine = textureSampleLevel(dustNoise, noiseSampler, p * vec3f(32.0, 72.0, 32.0) + fineOffset, 0.0).r; }
    let detail = 0.55 * cloudCoarse + 0.45 * cloudFine;
    let knot = smoothstep(0.45, 0.85, cloudFine);
    // Normalize modulation terms to unit mean over the 3D noise distribution.
    let starMod = (mix(0.4, 2.2, detail) + 1.8 * knot * knot) * 0.638;
    // Restore smooth diffuse emission where discrete clusters are faded out by angular size.
    let volScale = 1.0 - g.clusterWeight * g.clusterFractions;
    let light = vec3f(1.22, 1.0, 0.76) * (column.r * sech2.x * mix(0.84, 1.14, detail) + bulge)
        + vec3f(0.78, 1.0, 1.28) * (column.g * volScale.x) * sech2.y * starMod
        + vec3f(1.75, 1.0, 1.12) * (column.b * volScale.y) * sech2.y * starMod;
    // Turbulent screen (Fischera & Dopita 2005). The offset gives unit
    // mean over the filtered noise field; fade before the fine octave drops.
    let clumping = exp(12.0 * (detail - 0.5631));
    let dust = column.a * sech2.z * mix(clumping, 1.0, smoothstep(0.5, 2.2, mipLevel));
    return vec4f(light, dust);
}

fn erfApprox(x: f32) -> f32 {
    let t = 1.0 / (1.0 + 0.3275911 * abs(x));
    let p = (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t
        + 0.254829592)
        * t;
    return sign(x) * (1.0 - p * exp(-x * x));
}

fn pointPixel(pixel: vec2f, center: vec2f, sigma: f32) -> f32 {
    let p = pixel - center;
    let scale = 0.7071067811865475 / sigma;
    let a = (p - 0.5) * scale;
    let b = (p + 0.5) * scale;
    var weight: f32 = 0.25 * (erfApprox(b.x) - erfApprox(a.x)) * (erfApprox(b.y) - erfApprox(a.y));
    if surfaceBrightness {
        // Match the projected area of the diffuse light replaced by this point.
        let ndc = 2.0 * (center - g.viewport.xy) / g.viewport.zw - 1.0;
        let plane = (ndc + g.projectionOffset) / g.projectionScale;
        if fisheye {
            let theta = min(length(plane), 1.0) * 1.5707963267948966;
            if (theta > 0.000001) { weight *= theta / sin(theta); }
        } else {
            weight *= pow(1.0 + dot(plane, plane), 1.5);
        }
    }
    return weight;
}

fn volumeSpan(origin: vec3f, direction: vec3f, bounds: vec3f, rayStart: f32) -> vec2f {
    var entry: f32 = rayStart;
    var exit: f32 = 1.0e30;
    for (var axis = 0; axis < 3; axis++) {
        if (abs(direction[axis]) < 1.0e-12) {
            if (abs(origin[axis]) > bounds[axis]) {
                return vec2f(0.0);
            }
        } else {
            let a = (-bounds[axis] - origin[axis]) / direction[axis];
            let b = (bounds[axis] - origin[axis]) / direction[axis];
            entry = max(entry, min(a, b));
            exit = min(exit, max(a, b));
        }
    }
    return vec2f(entry, exit);
}

fn integrateSpheroid(origin: vec3f, direction: vec3f, t0: f32, t1: f32) -> vec3f {
    let a = dot(direction, direction);
    let b = dot(origin, direction);
    let perpendicular = cross(origin, direction);
    let transverse = dot(perpendicular, perpendicular) / a;
    let chordSquared = g.volumeBounds.y * g.volumeBounds.y - transverse;
    if (chordSquared <= 0.0) {
        return vec3f(0.0);
    }
    let halfChord = sqrt(chordSquared / a);
    let start = max(t0 + b / a, -halfChord);
    let end = min(t1 + b / a, halfChord);
    if (start >= end) {
        return vec3f(0.0);
    }
    var light: f32 = 0.0;
    let pref = sqrt(1.5707963267948966 / a);
    let halfA = sqrt(0.5 * a);
    for (var i: i32 = 0; i < 8; i++) {
        let s = g.spheroidSigma[i / 4][i % 4];
        let scale = halfA / s;
        let integ = max(0.0, erfApprox(end * scale) - erfApprox(start * scale));
        light += g.spheroidCoefficients[i / 4][i % 4] * exp(-0.5 * transverse / (s * s)) * s * pref * integ;
    }
    return vec3f(1.22, 1.0, 0.76) * light;
}

// Keep asinh in its own function: SPIRV-Cross otherwise emits duplicate HLSL
// temporaries when the result is used for both the start and the step.
fn warpCoordinate(y: f32, scale: f32) -> f32 {
    return asinh(y / scale);
}

fn integrateGalaxy(pixel: vec2f, origin: vec3f, direction: vec3f, rayStart: f32) -> vec3f {
    if ((g.analyticElliptical != 0)) {
        return integrateSpheroid(origin, direction, rayStart, 1.0e30);
    }
    let span = volumeSpan(origin, direction, g.volumeBounds, rayStart);
    var entry: f32 = span.x;
    var exit: f32 = span.y;
    if (entry >= exit) {
        return vec3f(0.0);
    }
    let dirLength = length(direction);
    var diskEntry: f32 = entry;
    var diskExit: f32 = exit;
    var light: vec3f = vec3f(0.0);
    if ((g.separableDisk != 0)) {
        let a = dot(direction.xz, direction.xz);
        if (a > 1.0e-12) {
            let b = dot(origin.xz, direction.xz);
            let c = dot(origin.xz, origin.xz) - g.volumeBounds.x * g.volumeBounds.x;
            let disc = b * b - a * c;
            if (disc <= 0.0) {
                return vec3f(0.0);
            }
            let s = sqrt(disc);
            entry = max(entry, (-b - s) / a);
            exit = min(exit, (-b + s) / a);
            if (entry >= exit) {
                return vec3f(0.0);
            }
        } else if (dot(origin.xz, origin.xz) >= g.volumeBounds.x * g.volumeBounds.x) {
            return vec3f(0.0);
        }
        let diskHalf = min(g.volumeBounds.y, 12.0 * g.diskScaleHeights.x);
        diskEntry = entry;
        diskExit = exit;
        if (abs(direction.y) < 1.0e-12) {
            if (abs(origin.y) > diskHalf) {
                return integrateSpheroid(origin, direction, entry, exit);
            }
        } else {
            let ta = (-diskHalf - origin.y) / direction.y;
            let tb = (diskHalf - origin.y) / direction.y;
            diskEntry = max(entry, min(ta, tb));
            diskExit = min(exit, max(ta, tb));
            if (diskEntry >= diskExit) {
                return integrateSpheroid(origin, direction, entry, exit);
            }
        }
        if (entry < diskEntry) {
            light += integrateSpheroid(origin, direction, entry, diskEntry);
        }
    }
    let rate = abs(direction) * g.volumeSize / (2.0 * g.volumeBounds);
    let insideDisk = (g.separableDisk != 0) && diskEntry == rayStart;
    let steps = select(clamp(i32(ceil((diskExit - diskEntry) * max(rate.x, max(rate.y, rate.z)))), 12, g.maxSteps),
                       min(192, 2 * g.maxSteps + 32), insideDisk);
    var ds: f32 = (diskExit - diskEntry) / f32(steps);
    let warped = (g.separableDisk != 0) && !insideDisk && abs(direction.y) * (diskExit - diskEntry) > 0.0001;
    let warpScale = min(0.035, 2.0 * g.diskScaleHeights.z);
    let yFirst = origin.y + direction.y * diskEntry;
    var expU = 1.0;
    var expDu = 1.0;
    if warped {
        let first = warpCoordinate(yFirst, warpScale);
        let last = warpCoordinate(origin.y + direction.y * diskExit, warpScale);
        expU = exp(first);
        expDu = exp((last - first) / f32(steps));
    }
    var invExpU = 1.0 / expU;
    let invExpDu = 1.0 / expDu;
    var previous: f32 = diskEntry;
    // Anchor interior samples to the observer. Redistributing every sample
    // as the midplane moves across the ray makes thin dust lanes shimmer.
    let nearSpan = 0.82 * min(1.0, 0.5 / max(abs(direction.y), 1.0e-6));
    let farSpan = 2.0 * length(g.volumeBounds);
    let samplePixel = select(pixel, pixel - g.viewport.xy, g.renderMode == 4);
    var jitter: f32;
    if (insideDisk) {
        jitter = 0.5;
    } else if ((g.separableDisk != 0)) {
        // Stratify each 2x2 block, but vary its phase so magnified dust lanes
        // do not reveal a repeating diagonal pattern as the camera moves.
        var h: vec3f = fract(floor(samplePixel.xyx * 0.5) * vec3f(0.1031, 0.1030, 0.0973));
        h += dot(h, h.yzx + 33.33);
        let parity = floor(samplePixel) - 2.0 * floor(samplePixel * 0.5);
        jitter = fract((h.x + h.y) * h.z + dot(parity, vec2f(0.5, 0.25)));
    } else {
        jitter = fract(52.9829189 * fract(dot(samplePixel, vec2f(0.06711056, 0.00583715))));
    }
    let mipScale = dirLength * g.pixelAngle * g.volumeSize.x / (2.0 * g.volumeBounds.x);
    let invVerticalNorm = 1.0 / max(4.0 * g.diskScaleHeights * tanh(min(vec3f(g.volumeBounds.y) / (2.0 * g.diskScaleHeights), vec3f(20.0))), vec3f(1.0e-6));
    var transmission: vec3f = vec3f(1.0);
    for (var i: i32 = 0; i < 192; i++) {
        if (i >= steps) {
            break;
        }
        let segmentStart = select(diskEntry + f32(i) * ds, previous, warped || insideDisk);
        var distance: f32 = segmentStart + jitter * ds;
        if (insideDisk) {
            if (previous >= diskExit) {
                break;
            }
            let u = f32(i + 1) / f32(steps);
            let u2 = u * u;
            let u4 = u2 * u2;
            // Keep fine spacing through the foreground, then cover the rest
            // of the bounding box without rescaling to the moving exit point.
            var next: f32 = min(diskExit, diskEntry + nearSpan * u + (farSpan - nearSpan) * u4 * u4 * u2);
            ds = next - previous;
            distance = previous + 0.5 * ds;
            previous = next;
        } else if (warped) {
            expU *= expDu;
            invExpU *= invExpDu;
            let next = select(diskEntry + (warpScale * 0.5 * (expU - invExpU) - yFirst) / direction.y, diskExit, i + 1 == steps);
            ds = max(next - previous, 0.0);
            distance = mix(previous, max(next, previous), jitter);
            previous = max(next, previous);
        }
        let mipLevel = clamp(log2(max((distance - rayStart) * mipScale, 1.0)) - 0.75, 0.0, 6.0);
        let p = origin + direction * distance;
        // A long edge-on step can straddle the entire core. Integrate its emission
        // over the segment while retaining the disk's local extinction weight.
        let integrateBulge = (g.separableDisk != 0) && ds > g.spheroidSigma[0].x
            && length(p) < 0.12 + ds;
        let voxel = galaxyDensity(p, mipLevel, invVerticalNorm, integrateBulge);
        let tau = extinctionColor * (voxel.a * ds);
        let attenuation = exp(-tau);
        let weight = select(
            (1.0 - attenuation) / max(tau, vec3f(0.000001)),
            1.0 - 0.5 * tau + tau * tau / 6.0,
            tau < vec3f(0.01));
        var emission: vec3f = voxel.rgb * ds;
        if (integrateBulge) {
            emission += integrateSpheroid(origin, direction, segmentStart, segmentStart + ds);
        }
        if (g.catalogScale > 0.0) {
            // Approximate the V=11 catalog's resolved giant/dwarf light.
            let ratio = max(length(p - g.catalogCenter) * g.catalogScale, 1.0e-8);
            let limit = -1.50514997832 * log2(ratio);
            emission *= 0.45 * (1.0 + erfApprox(-limit * 0.47140452079))
                + 0.05 * (1.0 + erfApprox((5.0 - limit) * 0.47140452079));
        }
        light += emission * transmission * weight;
        transmission *= attenuation;
        if (max(transmission.r, max(transmission.g, transmission.b)) < 0.004) {
            break;
        }
    }
    if ((g.separableDisk != 0) && diskExit < exit && max(transmission.r, max(transmission.g, transmission.b)) > 0.004) {
        light += transmission * integrateSpheroid(origin, direction, diskExit, exit);
    }
    return light;
}

fn galaxyPixel(pixel: vec2f, fragment: vec2f) -> vec3f {
    let ndc = 2.0 * (pixel - g.viewport.xy) / g.viewport.zw - 1.0;
    let plane = (ndc + g.projectionOffset) / g.projectionScale;
    var eyeRay: vec3f;
    var solidAngle: f32 = 4.0 / (g.viewport.z * g.viewport.w * abs(g.projectionScale.x * g.projectionScale.y));
    if fisheye {
        let radius = length(plane);
        if (radius > 1.0) {
            return vec3f(0.0);
        }
        let theta = radius * 1.5707963267948966;
        eyeRay = vec3f(
            plane * select(1.5707963267948966, sin(theta) / max(radius, 0.000001), radius > 0.000001),
            -cos(theta));
        solidAngle *= 2.4674011002723395;
        if !surfaceBrightness {
            if (theta > 0.000001) { solidAngle *= sin(theta) / theta; }
        }
    } else {
        eyeRay = normalize(vec3f(plane, -1.0));
        if !surfaceBrightness {
            solidAngle *= pow(1.0 + dot(plane, plane), -1.5);
        }
    }
    var origin: vec3f = g.cameraGalaxy;
    var rayStart: f32 = 0.0;
    if ((g.planeOrigin != 0)) {
        // Start near the galaxy, not at a distant camera whose low bits cannot hold its structure.
        origin = g.eyeToGalaxy * vec3f((ndc - g.rayCenter) * g.planeDistance / g.projectionScale, 0.0);
        rayStart = g.planeDistance / eyeRay.z;
    }
    return integrateGalaxy(fragment, origin, g.eyeToGalaxy * eyeRay, rayStart)
        * (g.radianceScale * g.logicalPixelArea * solidAngle);
}

@fragment fn fs(v: Vertex) -> SceneLight {
    let pixel = vec2f(v.position.x, g.targetHeight - v.position.y);
    if fisheye && length(pixel - g.viewport.xy - 0.5 * g.viewport.zw) > 0.5 * g.viewport.w {
        return sceneLight(vec4f(0));
    }
    if g.renderMode == 3 {
        return fieldLight(pixel);
    }
    if g.renderMode == 2 {
        return displayLight(v.flux * pointPixel(pixel, v.center, v.sigma));
    }
    var radiance = vec3f(0);
    if singleDisk {
        radiance = galaxyPixel(pixel, pixel);
    } else {
        if g.volumeWeight > 0 {
            let grid = g.samplingGrid;
            for (var y = 0; y < grid; y++) {
                for (var x = 0; x < grid; x++) {
                    let offset = (vec2f(f32(x), f32(y)) + 0.5) / f32(grid) - 0.5;
                    radiance += galaxyPixel(pixel + offset, pixel);
                }
            }
            radiance *= g.volumeWeight / f32(grid * grid);
        }
        if g.volumeWeight < 1 {
            let center = select(g.pointCenter, v.center, g.renderMode == 1);
            let flux = select(g.pointFlux, v.flux, g.renderMode == 1);
            radiance += flux * (pointPixel(pixel, center, g.pointSigma) * (1.0 - g.volumeWeight));
        }
    }
    if g.renderMode == 4 {
        return sceneLight(vec4f(min(radiance, vec3f(65504)), 1));
    }
    return displayLight(radiance);
}
