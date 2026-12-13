uniform highp sampler2D tex;
uniform highp int outputSize;
uniform highp int pass;
uniform float cameraEV;

const float MinimumHistogramEV = -24.0;
const float InvBinWidth = 2.0; // 0.5 EV per bin (128 bins across [-24, +40) EV)
const int HistogramColumns = 32;
const int HistogramBins = 128;
const float NormalizedScreenArea = 16384.0;
const float EmptyLogFlux = -60.0;

float spatialWeight(highp ivec2 tile, highp ivec2 gridSize)
{
    vec2 d = (vec2(tile) + 0.5) / vec2(gridSize) * 2.0 - 1.0;
    return 0.25 + 0.75 * exp(-1.5 * dot(d, d));
}

void main(void)
{
    highp ivec2 size = textureSize(tex, 0);
    if (pass == 0)
    {
        float linearLumSum = 0.0;
        float squaredLumSum = 0.0;
        float peak = 0.0;
        highp ivec2 coord = ivec2(gl_FragCoord.xy);
        highp ivec2 start = coord * size / outputSize;
        highp ivec2 end = (coord + 1) * size / outputSize;
        for (highp int y = start.y; y < end.y; ++y)
        {
            for (highp int x = start.x; x < end.x; ++x)
            {
                vec3 color = texelFetch(tex, ivec2(x, y), 0).rgb;
                if (any(isnan(color)))
                    continue;
                color = clamp(color, vec3(0.0), vec3(65504.0));
                peak = max(peak, max(color.r, max(color.g, color.b)));
                // This attachment contains linear light, before PSF soft clipping
                // and decorative glow. Atmosphere contributes even at clear depth.
                float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
                linearLumSum += luminance;
                squaredLumSum += luminance * luminance;
            }
        }
        // Normalize counts so full-screen sums stay well within FP16 range,
        // applying center-weighted spatial importance once per tile.
        float w = spatialWeight(coord, ivec2(outputSize));
        float normScale = NormalizedScreenArea / max(float(size.x) * float(size.y), 1.0);
        // Match both luminance moments with one representative brightness and area.
        // For N bright pixels on black this recovers their brightness and N, even
        // when a small source straddles several tiles with a faint background.
        float lum = linearLumSum > 0.0 ? squaredLumSum / linearLumSum : 0.0;
        float area = lum > 0.0 ? linearLumSum / lum : 0.0;
        float normLit = area * normScale * w;
        float weightedFlux = linearLumSum * normScale * w;
        float logFlux = weightedFlux > 0.0 ? max(log2(weightedFlux), EmptyLogFlux) : EmptyLogFlux;
        fragColor = vec4(lum > 0.0 ? log2(lum) : 0.0, normLit, logFlux, peak);
        return;
    }

    if (pass == 1)
    {
        highp int col = int(gl_FragCoord.x);
        highp int strip = int(gl_FragCoord.y);
        highp int startY = strip * size.y / outputSize;
        highp int endY = (strip + 1) * size.y / outputSize;
        if (col == HistogramColumns)
        {
            float tileArea = NormalizedScreenArea / max(float(size.x) * float(size.y), 1.0);
            float weightedTotal = 0.0;
            float weightedLit = 0.0;
            float fluxSum = 0.0;
            float peak = 0.0;
            for (highp int y = startY; y < endY; ++y)
            {
                for (highp int x = 0; x < size.x; ++x)
                {
                    vec4 tile = texelFetch(tex, ivec2(x, y), 0);
                    weightedTotal += spatialWeight(ivec2(x, y), size) * tileArea;
                    peak = max(peak, tile.a);
                    if (tile.g > 0.0)
                    {
                        weightedLit += tile.g;
                        fluxSum += exp2(tile.b);
                    }
                }
            }
            float logFlux = fluxSum > 0.0 ? max(log2(fluxSum), EmptyLogFlux) : EmptyLogFlux;
            fragColor = vec4(weightedTotal, weightedLit, logFlux, peak);
            return;
        }

        int baseBin = col * 4;
        vec4 bins = vec4(0.0);
        for (highp int y = startY; y < endY; ++y)
        {
            for (highp int x = 0; x < size.x; ++x)
            {
                vec4 tile = texelFetch(tex, ivec2(x, y), 0);
                if (tile.g <= 0.0)
                    continue;
                float physicalEV = tile.r - cameraEV;
                float pos = clamp((physicalEV - MinimumHistogramEV) * InvBinWidth,
                                  0.0, float(HistogramBins - 1));
                int b0 = int(floor(pos));
                float frac = pos - float(b0);
                int b1 = min(b0 + 1, HistogramBins - 1);
                if (b1 < baseBin || b0 > baseBin + 3)
                    continue;
                float wt = tile.g;
                int i0 = b0 - baseBin;
                int i1 = b1 - baseBin;
                if (i0 == i1)
                {
                    if (i0 == 0) bins.x += wt;
                    else if (i0 == 1) bins.y += wt;
                    else if (i0 == 2) bins.z += wt;
                    else if (i0 == 3) bins.w += wt;
                }
                else
                {
                    float w0 = wt * (1.0 - frac);
                    float w1 = wt * frac;
                    if (i0 == 0) bins.x += w0;
                    else if (i0 == 1) bins.y += w0;
                    else if (i0 == 2) bins.z += w0;
                    else if (i0 == 3) bins.w += w0;
                    if (i1 == 0) bins.x += w1;
                    else if (i1 == 1) bins.y += w1;
                    else if (i1 == 2) bins.z += w1;
                    else if (i1 == 3) bins.w += w1;
                }
            }
        }
        fragColor = bins;
        return;
    }

    int col = int(gl_FragCoord.x);
    if (col == HistogramColumns)
    {
        float weightedTotal = 0.0;
        float weightedLit = 0.0;
        float fluxSum = 0.0;
        float peak = 0.0;
        for (int y = 0; y < size.y; ++y)
        {
            vec4 row = texelFetch(tex, ivec2(col, y), 0);
            weightedTotal += row.r;
            weightedLit += row.g;
            if (row.g > 0.0)
                fluxSum += exp2(row.b);
            peak = max(peak, row.a);
        }
        float logFlux = fluxSum > 0.0 ? max(log2(fluxSum), EmptyLogFlux) : EmptyLogFlux;
        fragColor = vec4(weightedTotal, weightedLit, logFlux, peak);
        return;
    }

    vec4 totalBins = vec4(0.0);
    for (int y = 0; y < size.y; ++y)
        totalBins += texelFetch(tex, ivec2(col, y), 0);
    fragColor = totalBins;
}
