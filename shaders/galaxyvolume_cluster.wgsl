// SPDX-License-Identifier: GPL-2.0-or-later
fn diskVerticalVert(y: f32, height: f32) -> f32 {
    let u = abs(y) / (2.0 * height);
    let e = exp(-2.0 * u);
    let sech2 = 4.0 * e / ((1.0 + e) * (1.0 + e));
    let norm = 4.0 * height * tanh(min(g.volumeBounds.y / (2.0 * height), 20.0));
    return sech2 / max(norm, 1.0e-6);
}

@vertex fn vs(@location(0) pos: vec2f, @location(4) posRadius: vec4f, @location(5) fluxKind: vec4f) -> Vertex {
    let p = posRadius.xyz;
    let radius = posRadius.w;
    let eyePos = g.eyeCenter + g.galaxyToEye * p;
    let distR = length(eyePos);
    if (eyePos.z >= -1.0e-4 || distR <= 1.0e-5) {
        return Vertex(vec4f(2.0, 2.0, 2.0, 1.0), vec2f(0.0), vec3f(0.0), 1.0);
    }
    var ndc: vec2f;
    if fisheye {
        let dir = eyePos / distR;
        let rXY = length(dir.xy);
        let theta = acos(clamp(-dir.z, -1.0, 1.0));
        let plane = select(vec2f(0.0), dir.xy / max(rXY, 1.0e-6), rXY > 1.0e-6) * (theta / 1.5707963267948966);
        ndc = plane * g.projectionScale - g.projectionOffset;
    } else {
        let clip = g.projectionMatrix * vec4f(eyePos, 1.0);
        if (clip.w <= 0.0) {
            return Vertex(vec4f(2.0, 2.0, 2.0, 1.0), vec2f(0.0), vec3f(0.0), 1.0);
        }
        ndc = clip.xy / clip.w;
    }
    let dpi = sqrt(max(g.logicalPixelArea, 1.0));
    let rawSigma = radius / max(distR * g.pixelAngle, 1.0e-7);
    let sigmaPx = clamp(rawSigma, 0.55 * dpi, 4.5 * dpi);
    let center = (ndc * 0.5 + 0.5) * g.viewport.zw + g.viewport.xy;
    let halfNdc = (3.5 * sigmaPx) * 2.0 / g.viewport.zw;
    if (abs(ndc.x) > 1.0 + halfNdc.x || abs(ndc.y) > 1.0 + halfNdc.y) {
        return Vertex(vec4f(2.0, 2.0, 2.0, 1.0), vec2f(0.0), vec3f(0.0), 1.0);
    }

    // Foreground dust extinction along the ray from the cluster toward the camera.
    let rayToCam = normalize(g.eyeToGalaxy * (-eyePos));
    let dustHalf = min(g.volumeBounds.y, 10.0 * g.diskScaleHeights.z);
    var tMax: f32 = distR;
    let a = dot(rayToCam.xz, rayToCam.xz);
    if (a > 1.0e-8) {
        let b = dot(p.xz, rayToCam.xz);
        let c = dot(p.xz, p.xz) - g.volumeBounds.x * g.volumeBounds.x;
        tMax = min(tMax, (sqrt(max(0.0, b * b - a * c)) - b) / a);
    }
    if (abs(rayToCam.y) > 1.0e-6) {
        let tExit = (select(-dustHalf, dustHalf, rayToCam.y > 0.0) - p.y) / rayToCam.y;
        tMax = clamp(tExit, 0.0, tMax);
    }
    var tau: f32 = 0.0;
    if ((g.separableDisk != 0) && tMax > 1.0e-5) {
        let steps = clamp(i32(ceil(tMax * 64.0)), 10, 64);
        let dt = tMax / f32(steps);
        let mip = max(log2(max(distR * g.pixelAngle * 256.0, 1.0)) - 0.75, 0.0);
        let resolved = 1.0 - smoothstep(0.5, 2.5, mip);
        for (var i: i32 = 0; i < steps; i++) {
            var q: vec3f = p + rayToCam * ((f32(i) + 0.5) * dt);
            let uv = q.xz / (2.0 * g.volumeBounds.xz) + 0.5;
            var dustCol: f32 = textureSampleLevel(galaxySurface, surfaceSampler, uv, mip).a;
            dustCol *= 1.0 - smoothstep(0.92, 1.0, length(q.xz) / g.volumeBounds.x);
            if (resolved > 0.0) {
                let cloudOffset = g.patternPhase * vec3f(0.73, 0.41, 0.59);
                let height = textureSampleLevel(dustNoise, noiseSampler, vec3f(q.xz * 5.0, dot(q.xz, vec2f(2.7, -1.9))) + cloudOffset, 0.0).r;
                let coarseOffset = cloudOffset + (height - 0.5) * vec3f(0.65, -0.35, 0.8);
                let coarse = textureSampleLevel(dustNoise, noiseSampler, q * vec3f(10.0, 24.0, 10.0) + coarseOffset, 0.0).r;
                let fineOffset = vec3f(height, coarse, height - coarse);
                var fine: f32 = coarse;
                if (mip < 2.2) { fine = textureSampleLevel(dustNoise, noiseSampler, q * vec3f(32.0, 72.0, 32.0) + fineOffset, 0.0).r; }
                q.y -= g.diskScaleHeights.z * resolved * 7.0 * (height - 0.5);
                let clumping = exp(12.0 * (mix(coarse, fine, 0.45) - 0.5631));
                dustCol *= mix(clumping, 1.0, smoothstep(0.5, 2.2, mip));
            }
            tau += dustCol * diskVerticalVert(q.y, g.diskScaleHeights.z) * dt;
            if (tau > 10.0) {
                break;
            }
        }
    }
    let dustTransmission = exp(-extinctionColor * tau);

    let flux = fluxKind.rgb * (g.radianceScale * g.logicalPixelArea / max(distR * distR, 1.0e-6))
        * dustTransmission * (g.volumeWeight * g.clusterWeight);
    return Vertex(vec4f(ndc + pos * halfNdc, 0.0, 1.0), center, flux, sigmaPx);
}
