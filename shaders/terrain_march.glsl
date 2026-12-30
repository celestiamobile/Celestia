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
#ifdef TERRAIN_FIXED_WINDOW
        // No parent, rolling fade or polar fade: only page coverage varies.
        vec2 p = origin + (d * rate) * scale;
        p.x = mod(p.x, scale.x);
        float fine = detailWeight(p, heightPages);
        float value = fine > 0.0 ? fine * shadowHeight(tile + d * tileRate) : 0.0;
        if (fine < 1.0)
            value += (1.0 - fine) * baseHeight(sampleUV, texel, true);
        float e = heightRange.x + heightRange.y * value;
#else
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
#endif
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
