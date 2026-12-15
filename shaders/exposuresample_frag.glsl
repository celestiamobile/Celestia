uniform highp sampler2D tex;
uniform highp int outputSize;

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
}
