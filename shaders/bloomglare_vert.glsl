// Screen-space glare inspired by https://www.froyok.fr/blog/2021-09-ue4-custom-lens-flare/
layout(location = 0) in vec2 in_Position;
uniform highp sampler2D tex;
layout(std140) uniform BloomParams
{
    vec2 sceneSize;
    float zeroBorder;
    float sceneScale;
    float radius;
    float threshold;
    float saturation;
    float rayLength;
};
out vec2 glareUV;
out vec3 light;
flat out vec3 ghost;

const vec3 weights = vec3(0.2126, 0.7152, 0.0722);

float diagonalCurvature(vec2 uv, vec2 stepUV, float luminance)
{
    float a = dot(textureLod(tex, uv - stepUV, 0.0).rgb, weights) / luminance;
    float b = dot(textureLod(tex, uv + stepUV, 0.0).rgb, weights) / luminance;
    return -log(max(a * b, 1e-12));
}

struct Peak
{
    vec2 offset;
    float strength;
    float intensity;
    float maximum;
};

Peak findPeak(vec2 uv, vec2 spacing, float luminance, vec2 limits)
{
    float cutoff = limits.x * sceneScale;
    if (luminance <= cutoff)
        return Peak(vec2(0.0), 0.0, 0.0, 0.0);

    vec2 dx = vec2(spacing.x, 0.0);
    vec2 dy = vec2(0.0, spacing.y);
    float left = dot(textureLod(tex, uv - dx, 0.0).rgb, weights);
    float right = dot(textureLod(tex, uv + dx, 0.0).rgb, weights);
    float down = dot(textureLod(tex, uv - dy, 0.0).rgb, weights);
    float up = dot(textureLod(tex, uv + dy, 0.0).rgb, weights);
    // Fit a Gaussian peak and crossfade between blocks near the midpoint.
    vec2 lo = log(max(vec2(left, down) / luminance, vec2(0.001)));
    vec2 hi = log(max(vec2(right, up) / luminance, vec2(0.001)));
    // Estimate a missing edge sample from the steepest measured falloff.
    vec2 falloff = min(lo, hi);
    vec2 edge = vec2(min(falloff.x, falloff.y));
    lo = mix(lo, edge, lessThan(uv, spacing));
    hi = mix(hi, edge, greaterThan(uv, 1.0 - spacing));
    vec2 curvature = -lo - hi;
    vec2 peak = 0.5 * (hi - lo) / max(curvature, vec2(0.001));
    vec2 weight = 1.0 - smoothstep(vec2(0.25), vec2(0.75), abs(peak));
    if (min(curvature.x, curvature.y) <= 0.0 || weight.x * weight.y == 0.0)
        return Peak(vec2(0.0), 0.0, 0.0, 0.0);

    // A ridge has little curvature along its length, regardless of orientation.
    float d1 = diagonalCurvature(uv, dx + dy, luminance);
    float d2 = diagonalCurvature(uv, dx - dy, luminance);
    float spread = length(vec2(curvature.x - curvature.y, 0.5 * (d1 - d2)));
    float narrow = 0.5 * min(curvature.x + curvature.y - spread, min(d1, d2));
    float strength = smoothstep(0.0, 0.25, narrow) * weight.x * weight.y;
    if (strength == 0.0)
        return Peak(vec2(0.0), 0.0, 0.0, 0.0);

    float maximum = luminance * exp(0.5 * dot(curvature, peak * peak));
    // A fitted peak can already be bright at the sampled cutoff.
    float intensity = smoothstep(limits.x, limits.y, maximum / sceneScale)
                    * smoothstep(cutoff, 2.0 * cutoff, luminance);
    return Peak(peak, strength, intensity, maximum);
}

void main()
{
    ivec2 grid = textureSize(tex, 0);
    int count = grid.x * grid.y;
    int block = gl_InstanceID % count;
    int layer = gl_InstanceID / count;
    vec2 limits = layer == 0 ? vec2(threshold, saturation) : vec2(32.0, 512.0);
    ghost = vec3(0.0);
    ivec2 cell = ivec2(block % grid.x, block / grid.x);
    vec2 spacing = 1.0 / vec2(grid);
    vec2 uv = (vec2(cell) + 0.5) / vec2(grid);
    vec3 center = textureLod(tex, uv, 0.0).rgb;
    float luminance = dot(center, weights);
    gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
    Peak peak = findPeak(uv, spacing, luminance, limits);
    float energy = peak.strength * peak.intensity;
    if (energy == 0.0)
        return;

    // Shrink weak peaks without shortening either half of a midpoint crossfade.
    float area = peak.intensity * min(4.0 * peak.strength, 1.0);
    // Multiple cells can claim one bright disc. Share light only between
    // candidates that actually contribute, including diagonal neighbors.
    float disc = smoothstep(32.0, 256.0, peak.maximum / sceneScale);
    if (disc > 0.0)
    {
        float total = energy;
        float squared = energy * energy;
        for (int y = -2; y <= 2; ++y)
            for (int x = -2; x <= 2; ++x)
            {
                ivec2 p = cell + ivec2(x, y);
                if ((x == 0 && y == 0) || any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, grid)))
                    continue;
                vec2 q = (vec2(p) + 0.5) / vec2(grid);
                float neighbor = dot(textureLod(tex, q, 0.0).rgb, weights);
                if (neighbor <= limits.x * sceneScale)
                    continue;
                // A valley between peaks indicates two separate sources.
                float middle = dot(textureLod(tex, 0.5 * (uv + q), 0.0).rgb, weights);
                float overlap = smoothstep(0.8, 1.0, middle / min(luminance, neighbor));
                if (overlap == 0.0)
                    continue;
                Peak other = findPeak(q, spacing, neighbor, limits);
                float contribution = other.strength * other.intensity;
                total += overlap * contribution;
                squared += overlap * contribution * contribution;
            }
        float blend = disc * smoothstep(0.5, 1.0, total);
        energy = mix(energy, energy * energy / max(squared, 0.01), blend);
        // Taper negligible copies without shortening the main rays.
        area = mix(area, peak.intensity * min(64.0 * energy, 1.0), blend);
    }
    glareUV = in_Position * vec2(0.5, -0.5) + 0.5;
    light = center * (energy * 80.0 * sceneScale / luminance);
    vec2 origin = uv + spacing * peak.offset;
    vec2 offset = in_Position * (rayLength * sceneSize.y * sqrt(area));
    if (layer != 0)
    {
        vec2 axis = origin - 0.5;
        float visibility = smoothstep(0.0, 0.12, length(axis * sceneSize) / sceneSize.y)
                         * (1.0 - smoothstep(0.45, 0.5, max(abs(axis.x), abs(axis.y))));
        visibility *= smoothstep(0.0001, 0.0004, energy * visibility);
        if (visibility == 0.0)
            return;
        // One strip along the optical axis covers all five ghosts, including their rims.
        vec2 source = axis * sceneSize / sceneSize.y;
        vec2 dir = normalize(source);
        vec2 point = source * mix(-1.12, 0.63, glareUV.x)
                   + 0.16 * (dir * in_Position.x + vec2(-dir.y, dir.x) * in_Position.y);
        ghost = vec3(source * vec2(1.0, -1.0), 1.0);
        glareUV = point * vec2(1.0, -1.0);
        light *= 0.125 * visibility;
        origin = vec2(0.5);
        offset = point * sceneSize.y;
    }
    gl_Position = vec4(2.0 * (origin + offset / sceneSize) - 1.0, 0.0, 1.0);
}
