uniform highp sampler2D tex;
uniform float cameraEV;
uniform float whiteRadiance;

const float MinimumHistogramEV = -24.0;
const float InvBinWidth = 1.0; // 1 EV per bin across [-24, +40) EV
const int HistogramColumns = 16;
const int HistogramBins = 4 * HistogramColumns;
const float EmptyLogFlux = -60.0;

void main(void)
{
    meterColor = vec4(0.0);
    highp ivec2 size = textureSize(tex, 0);
    highp int col = int(gl_FragCoord.x);
    highp int y = int(gl_FragCoord.y);
    if (col == HistogramColumns)
    {
        float whiteEV = log2(whiteRadiance) + cameraEV;
        float brightArea = 0.0;
        float brightSum = 0.0;
        float fluxSum = 0.0;
        float peak = 0.0;
        for (highp int x = 0; x < size.x; ++x)
        {
            vec4 tile = texelFetch(tex, ivec2(x, y), 0);
            peak = max(peak, tile.a);
            if (tile.g > 0.0)
            {
                // Bound each sample before averaging so that a point cannot
                // contribute more than its area, regardless of brightness.
                float light = exp2(min(tile.r - whiteEV, 0.0));
                // Count a full tile at six stops below white; suppress
                // diffuse light quadratically below that level.
                float visibility = min(light * exp2(6.0), 1.0);
                float weight = tile.g * visibility * visibility;
                brightArea += weight;
                brightSum += weight * light;
                fluxSum += exp2(tile.b);
            }
        }
        // Preserve small moments through the half-float strip and reduction buffers.
        vec3 sums = vec3(brightArea, brightSum, fluxSum);
        fragColor = vec4(log2(max(sums, vec3(exp2(EmptyLogFlux)))), peak);
        return;
    }

    vec4 centers = float(col * 4) + vec4(0.0, 1.0, 2.0, 3.0);
    float offset = (cameraEV + MinimumHistogramEV) * InvBinWidth;
    vec4 bins = vec4(0.0);
    for (highp int x = 0; x < size.x; ++x)
    {
        vec4 tile = texelFetch(tex, ivec2(x, y), 0);
        float pos = clamp(tile.r * InvBinWidth - offset,
                          0.0, float(HistogramBins - 1));
        vec4 weights = max(1.0 - abs(vec4(pos) - centers), 0.0);
        bins += tile.g * weights;
    }
    fragColor = bins;
}
