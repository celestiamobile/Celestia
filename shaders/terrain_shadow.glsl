out vec4 terrainClearance;
float filteredGap(float gap, float d, float width)
{
    // Keep the angular penumbra intact. Outside it, attenuate near-field
    // slopes so one height texel cannot dominate a stretched cliff triangle.
    return mix(clamp(gap, -terrainPenumbra, terrainPenumbra), gap, d / (d + width));
}

const float horizonTexels = 213.97;
const float maxHorizon = 0.04;

float traceHorizon(vec2 uv, vec2 texel, vec2 rate, float slope, float h,
                   float spacing, float reachStep, float limit, bool local)
{
    // Clipping too close to zero pins steep shadow edges to triangle midpoints.
    const float maxClearance = 2.0;
    const float filterTexels = 8.0;
    float clearance = maxClearance;
    float bias = heightRange.y / (2.0 * heightLevels);
    float d = spacing;
    float best = 0.0;
    float bestGap = 0.0;
    float filterWidth = filterTexels * spacing;
    // Spend more samples where a texel spans several height increments.
    // Keep the pattern independent of the Sun's motion.
    float stepGrowth = mix(0.034, 0.16, smoothstep(0.25, 1.0, bias * 2.0 / spacing));
    // Sparse surveys can skip enough levels to need growth above 0.16 in 64 steps.
    if (reachStep > spacing)
        stepGrowth = max(stepGrowth, 0.034 + 0.017 * log2(reachStep / spacing));
    // Keep the original 24-step endpoint even when the next step overshoots.
    // Only refinement reaches farther; the Sun-dependent limit can stop us early.
    float horizon = min(maxHorizon, horizonTexels * reachStep);
    vec2 scale = vec2(2.0, 1.0) * heightTile.z;
    vec2 tile = mod(uv * scale, 4.0);
    vec2 tileRate = rate * scale;
    // If the parent covers the whole ray, only the fine blend varies per tap.
    bool covered = !local && hasTerrainParent() &&
                   insideWindow(uv, limit * rate, heightParent.xyz, heightParentPages, 0.0);
    bool resident = covered && insideWindow(uv, limit * rate, heightTile.xyz, heightPages, 0.0);
    // Jump to the six refinement taps as soon as the next step is out of range.
    const int marchSteps = 64;
    for (int i = 0; i < marchSteps + 6; ++i)
    {
        bool refining = i >= marchSteps;
        if (refining)
        {
            int tap = i - marchSteps - 3;
            tap += int(tap >= 0); // The crest itself was already sampled.
            float stepSize = (best * min(stepGrowth, 0.16) + spacing) * 0.25;
            d = best + float(tap) * stepSize;
            if (d > limit)
                break;
            if (d < spacing)
                continue;
        }
        vec2 sampleUV = uv + d * rate;
        if (sampleUV.y <= 0.0 || sampleUV.y >= 1.0)
        {
            if (i == 0)
                return filteredGap(0.4, 1.0, filterTexels);
            if (!refining)
                i = marchSteps - 1;
            continue;
        }
        float e;
        if (local)
        {
            e = heightRange.x + heightRange.y * shadowHeight(tile + d * tileRate);
        }
        else if (covered)
        {
            float fine = windowWeight(uv, d * rate, heightTile.xyz, heightPages, heightWindowFade, resident);
            float value = fine > 0.0 ? fine * shadowHeight(tile + d * tileRate) : 0.0;
            if (fine < 1.0)
                value += (1.0 - fine) * atlasHeight(heightFallback, heightParent.z, uv, d * rate, true);
            e = heightRange.x + heightRange.y * value;
        }
        else
        {
            e = elevation(uv, texel, d * rate, true);
        }
        float gap = slope + 0.5 * d + (h + bias - e) / d;
        clearance = min(clearance, filteredGap(gap, d, filterWidth));
        if (refining)
            continue;
        // Refine the actual horizon, independent of the interpolation filter.
        if (i == 0 || gap < bestGap)
        {
            bestGap = gap;
            best = d;
        }
        float next = min(horizon, d * (1.0 + stepGrowth) + spacing);
        if (d >= horizon || next > limit || clearance <= -maxClearance)
            i = clearance <= -maxClearance ? marchSteps + 6 : marchSteps - 1;
        d = next;
    }
    return max(clearance, -maxClearance);
}

float terrainLight(vec2 uv, vec2 texel, vec3 up, vec3 east, float c, float h, vec3 light)
{
    float vertical = dot(up, light);
    if (vertical <= 0.0 || vertical > 0.9999 || c < 0.01)
        return filteredGap(0.4, 1.0, 8.0);
    vec2 dir = vec2(dot(east, light), -dot(cross(up, east), light));
    float horizontal = length(dir);
    float slope = vertical / horizontal;
    vec2 rate = dir / (horizontal * terrainPi * vec2(2.0 * c, 1.0));
    float reachStep = terrainPi * terrainStep(uv, texel).y;
    float spacing = reachStep;
    if (hasTerrainParent())
    {
        // A coarse first step must not jump over fine relief in the fade.
        float tileSpan = terrainPi / heightTile.z;
        spacing = min(reachStep, tileSpan * max(1.0 / heightTile.w, c * outsideWindow(uv)));
        // Retain the parent's horizon without widening steps past the distance cap.
        float parentStep = terrainPi / (heightParent.z * heightTile.w);
        reachStep = max(reachStep, min(parentStep, maxHorizon / horizonTexels));
    }
    // Keep the first sample as the light rises above the highest terrain.
    // Include the three outward refinement taps (up to 240.4 texels).
    float limit = min(min(maxHorizon, 241.0 * reachStep), max(spacing, (heightRange.x + heightRange.y - h) / slope));
    // Keep untraced vertices on the same scale as a lit one-texel sample.
    if (spacing > limit)
        return filteredGap(0.4, 1.0, 8.0);
    if (insideDetail(uv, limit * rate))
        return traceHorizon(uv, texel, rate, slope, h, spacing, reachStep, limit, true);
    return traceHorizon(uv, texel, rate, slope, h, spacing, reachStep, limit, false);
}
