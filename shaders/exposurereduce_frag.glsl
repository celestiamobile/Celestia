uniform highp sampler2D tex;

const int HistogramColumns = 16;
const float EmptyLogFlux = -60.0;

void main(void)
{
    meterColor = vec4(0.0);
    highp ivec2 size = textureSize(tex, 0);
    int col = int(gl_FragCoord.x);
    if (col == HistogramColumns)
    {
        vec3 sums = vec3(0.0);
        float peak = 0.0;
        for (int y = 0; y < size.y; ++y)
        {
            vec4 row = texelFetch(tex, ivec2(col, y), 0);
            sums += mix(vec3(0.0), exp2(row.rgb), greaterThan(row.rgb, vec3(EmptyLogFlux)));
            peak = max(peak, row.a);
        }
        fragColor = vec4(log2(max(sums, vec3(exp2(EmptyLogFlux)))), peak);
        return;
    }

    vec4 totalBins = vec4(0.0);
    for (int y = 0; y < size.y; ++y)
        totalBins += texelFetch(tex, ivec2(col, y), 0);
    fragColor = totalBins;
}
