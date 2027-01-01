// Match the aperture sprites in bloomglare_vert.glsl.
struct BloomParams {
    sceneSize: vec2f,
    zeroBorder: f32,
    sceneScale: f32,
    radius: f32,
    threshold: f32,
    saturation: f32,
    rayLength: f32,
}
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var<uniform> params: BloomParams;
@group(0) @binding(2) var sourceSampler: sampler;
@group(0) @binding(3) var starburst: texture_2d<f32>;
@group(0) @binding(4) var glareSampler: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) glareUV: vec2f,
    @location(1) light: vec3f,
    @location(2) @interpolate(flat) ghost: vec3f,
}

const weights = vec3f(0.2126, 0.7152, 0.0722);

fn diagonalCurvature(uv: vec2f, stepUV: vec2f, luminance: f32) -> f32 {
    let a = dot(textureSampleLevel(tex, sourceSampler, uv - stepUV, 0.0).rgb, weights) / luminance;
    let b = dot(textureSampleLevel(tex, sourceSampler, uv + stepUV, 0.0).rgb, weights) / luminance;
    return -log(max(a * b, 1e-12));
}

struct Peak {
    offset: vec2f,
    strength: f32,
    intensity: f32,
    maximum: f32,
}

fn findPeak(uv: vec2f, spacing: vec2f, luminance: f32, limits: vec2f) -> Peak {
    let cutoff = limits.x * params.sceneScale;
    if luminance <= cutoff {
        return Peak();
    }
    let dx = vec2f(spacing.x, 0);
    let dy = vec2f(0, spacing.y);
    let left = dot(textureSampleLevel(tex, sourceSampler, uv - dx, 0.0).rgb, weights);
    let right = dot(textureSampleLevel(tex, sourceSampler, uv + dx, 0.0).rgb, weights);
    let down = dot(textureSampleLevel(tex, sourceSampler, uv - dy, 0.0).rgb, weights);
    let up = dot(textureSampleLevel(tex, sourceSampler, uv + dy, 0.0).rgb, weights);
    // Fit a Gaussian peak and crossfade between blocks near the midpoint.
    var lo = log(max(vec2f(left, down) / luminance, vec2f(0.001)));
    var hi = log(max(vec2f(right, up) / luminance, vec2f(0.001)));
    let falloff = min(lo, hi);
    let edge = vec2f(min(falloff.x, falloff.y));
    lo = select(lo, edge, uv < spacing);
    hi = select(hi, edge, uv > 1.0 - spacing);
    let curvature = -lo - hi;
    let peak = 0.5 * (hi - lo) / max(curvature, vec2f(0.001));
    let weight = 1.0 - smoothstep(vec2f(0.25), vec2f(0.75), abs(peak));
    if min(curvature.x, curvature.y) <= 0.0 || weight.x * weight.y == 0.0 {
        return Peak();
    }
    let d1 = diagonalCurvature(uv, dx + dy, luminance);
    let d2 = diagonalCurvature(uv, dx - dy, luminance);
    let spread = length(vec2f(curvature.x - curvature.y, 0.5 * (d1 - d2)));
    let narrow = 0.5 * min(curvature.x + curvature.y - spread, min(d1, d2));
    let strength = smoothstep(0.0, 0.25, narrow) * weight.x * weight.y;
    if strength == 0.0 {
        return Peak();
    }
    let maximum = luminance * exp(0.5 * dot(curvature, peak * peak));
    let intensity = smoothstep(limits.x, limits.y, maximum / params.sceneScale)
                  * smoothstep(cutoff, 2.0 * cutoff, luminance);
    return Peak(peak, strength, intensity, maximum);
}

@vertex fn vs(@location(0) pos: vec2f, @builtin(instance_index) instance: u32) -> Vertex {
    let grid = textureDimensions(tex);
    let count = grid.x * grid.y;
    let block = instance % count;
    let layer = instance / count;
    let limits = select(vec2f(32.0, 512.0), vec2f(params.threshold, params.saturation), layer == 0u);
    let cell = vec2u(block % grid.x, block / grid.x);
    let spacing = 1.0 / vec2f(grid);
    let uv = (vec2f(cell) + 0.5) / vec2f(grid);
    let center = textureSampleLevel(tex, sourceSampler, uv, 0.0).rgb;
    let luminance = dot(center, weights);
    let peak = findPeak(uv, spacing, luminance, limits);
    var energy = peak.strength * peak.intensity;
    if energy == 0.0 {
        return Vertex(vec4f(2, 2, 0, 1), vec2f(0), vec3f(0), vec3f(0));
    }
    var area = peak.intensity * min(4.0 * peak.strength, 1.0);
    let disc = smoothstep(32.0, 256.0, peak.maximum / params.sceneScale);
    if disc > 0.0 {
        var total = energy;
        var squared = energy * energy;
        for (var y = -2; y <= 2; y++) {
            for (var x = -2; x <= 2; x++) {
                let p = vec2i(cell) + vec2i(x, y);
                if (x == 0 && y == 0) || any(p < vec2i(0)) || any(p >= vec2i(grid)) {
                    continue;
                }
                let q = (vec2f(p) + 0.5) / vec2f(grid);
                let neighbor = dot(textureSampleLevel(tex, sourceSampler, q, 0.0).rgb, weights);
                if neighbor <= limits.x * params.sceneScale {
                    continue;
                }
                let middle = dot(textureSampleLevel(tex, sourceSampler, 0.5 * (uv + q), 0.0).rgb, weights);
                let overlap = smoothstep(0.8, 1.0, middle / min(luminance, neighbor));
                if overlap == 0.0 {
                    continue;
                }
                let other = findPeak(q, spacing, neighbor, limits);
                let contribution = other.strength * other.intensity;
                total += overlap * contribution;
                squared += overlap * contribution * contribution;
            }
        }
        let blend = disc * smoothstep(0.5, 1.0, total);
        energy = mix(energy, energy * energy / max(squared, 0.01), blend);
        area = mix(area, peak.intensity * min(64.0 * energy, 1.0), blend);
    }
    var light = center * (energy * 80.0 * params.sceneScale / luminance);
    var origin = uv + spacing * peak.offset;
    var offset = pos * (params.rayLength * params.sceneSize.y * sqrt(area));
    var glareUV = pos * 0.5 + 0.5;
    var ghost = vec3f(0);
    if layer != 0u {
        let axis = origin - 0.5;
        var visibility = smoothstep(0.0, 0.12, length(axis * params.sceneSize) / params.sceneSize.y)
                       * (1.0 - smoothstep(0.45, 0.5, max(abs(axis.x), abs(axis.y))));
        visibility *= smoothstep(0.0001, 0.0004, energy * visibility);
        if visibility == 0.0 {
            return Vertex(vec4f(2, 2, 0, 1), vec2f(0), vec3f(0), vec3f(0));
        }
        let source = axis * params.sceneSize / params.sceneSize.y;
        let dir = normalize(source);
        let point = source * mix(-1.12, 0.63, glareUV.x)
                  + 0.16 * (dir * pos.x + vec2f(-dir.y, dir.x) * pos.y);
        ghost = vec3f(source, 1.0);
        glareUV = point;
        light *= 0.125 * visibility;
        origin = vec2f(0.5);
        offset = point * params.sceneSize.y;
    }
    let position = 2.0 * (origin + offset / params.sceneSize) - 1.0;
    return Vertex(vec4f(position.x, -position.y, 0, 1), glareUV, light, ghost);
}

fn sampleIntensity(uv: vec2f) -> vec3f {
    let profile = textureSampleLevel(starburst, glareSampler, uv, 0.0).rgb;
    let squared = profile * profile;
    return squared * squared;
}

@fragment fn fs(v: Vertex) -> @location(0) vec4f {
    let d = 0.25 * fwidth(v.glareUV);
    if v.ghost.z > 0.0 {
        const lenses = array(vec2f(0.63, 0.095), vec2f(0.23, 0.019),
            vec2f(-0.34, 0.042), vec2f(-0.56, 0.013), vec2f(-1.12, 0.126));
        const coating = array(vec3f(0.85, 0.28, 0.08), vec3f(0.55, 1.9, 1.35),
            vec3f(0.18, 0.62, 1.1), vec3f(2.1, 1.4, 0.35), vec3f(0.25, 0.48, 0.32));
        var result = vec3f(0);
        for (var i = 0; i < 5; i++) {
            let local = (v.glareUV - v.ghost.xy * lenses[i].x) / lenses[i].y;
            let p = abs(local);
            if max(p.x, p.y) > 1.25 {
                continue;
            }
            let hexagon = max(p.y, dot(p, vec2f(0.8660254, 0.5)));
            let soft = i == 0 || i == 4;
            let r = mix(hexagon, length(p), select(0.25, 0.85, soft));
            let pupil = local + v.ghost.xy * select(-0.88, 0.88, i < 2);
            let transmission = 1.0 - smoothstep(0.69, 1.08, length(pupil));
            let edge = vec3f(r) - vec3f(0.76, 0.80, 0.84);
            let rim = exp(-edge * edge * select(260.0, 95.0, soft));
            let disc = vec3f(1) - smoothstep(vec3f(-0.15), vec3f(0.14), edge);
            result += coating[i] * transmission * (0.44 * disc + 0.56 * rim);
        }
        return vec4f(v.light * result, 0);
    }
    let e = vec2f(d.x, -d.y);
    let total = sampleIntensity(v.glareUV - d) + sampleIntensity(v.glareUV + d)
              + sampleIntensity(v.glareUV - e) + sampleIntensity(v.glareUV + e);
    return vec4f(v.light * (0.25 * total), 0);
}
