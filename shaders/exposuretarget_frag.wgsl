// SPDX-License-Identifier: GPL-2.0-or-later
fn encodeEV(ev: f32) -> vec2f {
    let encoded = floor((ev + 40.0) * (65535.0 / 64.0) + 0.5);
    let high = floor(encoded / 256.0);
    return vec2f(high, encoded - high * 256.0) / 255.0;
}

fn spotCoverage(area: f32, spot: f32) -> f32 {
    let ratio = area / spot;
    let squared = ratio * ratio;
    return squared * squared / (1.0 + squared * squared);
}

// Ward Larson et al. threshold-versus-intensity fit, in log10 cd/m².
fn thresholdEV(luminanceEV: f32) -> f32 {
    let x = luminanceEV / log2(10.0);
    var t: f32;
    if x < -3.94 {
        t = -2.86;
    } else if x < -1.44 {
        t = pow(0.405 * x + 1.6, 2.18) - 2.86;
    } else if x < -0.0184 {
        t = x - 0.395;
    } else if x < 1.9 {
        t = pow(0.249 * x + 0.65, 2.7) - 0.72;
    } else {
        t = x - 1.255;
    }
    return t * log2(10.0);
}

@fragment fn fs() -> @location(0) vec4f {
    let stats = textureLoad(tex, vec2i(16, 0), 0);
    let peak = stats.a;
    var subjectEV = p.maxEV;
    var subjectProtection = 0.0;
    if peak > 0.0 {
        let spotArea = p.weightedTotal * (4.0 / (256.0 * 256.0));
        let unitEV = log2(p.radiancePerNit);
        let highlightEV = unitEV + log2(2.0e8);
        var highlightArea = 0.0;
        var cumulativeTop = 0.0;
        var totalPerceptual = 0.0;
        var histogram: array<f32, 64>;
        for (var col = 15; col >= 0; col--) {
            let bins = textureLoad(tex, vec2i(col, 0), 0);
            for (var channel = 3; channel >= 0; channel--) {
                let i = col * 4 + channel;
                let w = bins[channel];
                if w <= 0.0 { continue; }
                let binEV = -24.0 + f32(i);
                highlightArea += w * clamp(binEV - highlightEV + 1.0, 0.0, 1.0);
                let nextTop = cumulativeTop + w;
                let keep = clamp(nextTop - spotArea, 0.0, w);
                histogram[i] = keep * exp2(binEV / 3.0);
                totalPerceptual += histogram[i];
                cumulativeTop = nextTop;
            }
        }
        if totalPerceptual > 0.0 {
            let lowThreshold = totalPerceptual * 0.30;
            let highThreshold = totalPerceptual * 0.95;
            var cumulative = 0.0;
            var trimmedLogSum = 0.0;
            var trimmedWeight = 0.0;
            for (var i = 0; i < 64; i++) {
                let pw = histogram[i];
                if pw <= 0.0 { continue; }
                let low = max(cumulative, lowThreshold);
                let high = min(cumulative + pw, highThreshold);
                if high > low {
                    let take = high - low;
                    trimmedLogSum += take * (-24.0 + f32(i));
                    trimmedWeight += take;
                }
                cumulative += pw;
            }
            if trimmedWeight > 0.0 {
                var subjectLogLum = trimmedLogSum / trimmedWeight;
                // Limit compact highlights, restoring surface detail over four
                // doublings of apparent diameter (2 to 512 metering spots).
                let logSpots = log2(max(1.0, highlightArea / spotArea));
                let compact = 1.0 - smoothstep(1.0, 9.0, logSpots);
                subjectLogLum -= compact * max(subjectLogLum - highlightEV, 0.0);
                let limitEV = thresholdEV(log2(50.0)) - thresholdEV(subjectLogLum - unitEV)
                            - log2(100.0) - unitEV + p.compensationEV;
                let raw = clamp(min(log2(p.middleGray) - subjectLogLum, limitEV), -39.0, p.maxEV);
                subjectEV = mix(p.maxEV, raw, smoothstep(spotArea, 2.0 * spotArea, cumulativeTop));

                // Protect a broadly lit scene, fading out as the highlight
                // grows from 32 to 512 metering spots.
                let litFraction = exp2(stats.r) / p.weightedTotal;
                subjectProtection = smoothstep(0.25, 0.75, litFraction) * (1.0 - smoothstep(5.0, 9.0, logSpots));
            }
        }
        if stats.g > -60.0 {
            let meanLight = exp2(stats.g - stats.r);
            let white = spotCoverage(exp2(stats.r), max(spotArea, p.pointArea)) * meanLight;
            if white > 0.0 {
                subjectEV = min(subjectEV, log2(p.middleGray / (white * p.whiteRadiance)));
            }
        }
    }
    var targetEV = subjectEV;
    if stats.b > -59.0 {
        let logMeanFlux = stats.b - log2(p.weightedTotal) - p.cameraEV;
        let fluxEV = log2(p.middleGray * (6.0 / 0.18)) - logMeanFlux;
        let h = max(1.0 - abs(subjectEV - fluxEV), 0.0);
        targetEV = min(subjectEV, fluxEV) - h * h * 0.25;
        // A compact highlight may cost a well-lit subject at most one stop.
        targetEV += subjectProtection * max(subjectEV - 1.0 - targetEV, 0.0);
    }
    targetEV = clamp(targetEV, -39.0, p.maxEV);
    var meterEV = p.maxEV;
    if peak > 0.0 { meterEV = clamp(p.cameraEV + log2(8.0 / peak), -39.0, p.maxEV); }
    return vec4f(select(encodeEV(targetEV), vec2f(0), peak >= 65504.0), encodeEV(meterEV));
}
