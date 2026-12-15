uniform highp sampler2D tex;

const int HistogramColumns = 32;
const float EmptyLogFlux = -60.0;

void main(void)
{
    meterColor = vec4(0.0);
    highp ivec2 size = textureSize(tex, 0);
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
