uniform highp sampler2D tex;
uniform highp int outputSize;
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
    meterColor = vec4(0.0);
    highp ivec2 size = textureSize(tex, 0);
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

    vec4 centers = float(col * 4) + vec4(0.0, 1.0, 2.0, 3.0);
    vec4 bins = vec4(0.0);
    for (highp int y = startY; y < endY; ++y)
    {
        for (highp int x = 0; x < size.x; ++x)
        {
            vec4 tile = texelFetch(tex, ivec2(x, y), 0);
            float physicalEV = tile.r - cameraEV;
            float pos = clamp((physicalEV - MinimumHistogramEV) * InvBinWidth,
                              0.0, float(HistogramBins - 1));
            vec4 weights = max(1.0 - abs(vec4(pos) - centers), 0.0);
            bins += tile.g * weights;
        }
    }
    fragColor = bins;
}
