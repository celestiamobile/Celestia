uniform highp sampler2D meterTex;
uniform float maxEV;
uniform float middleGray;
uniform float cameraEV;

const int HistogramColumns = 32;
const int HistogramSize = 128;
const float MinimumHistogramEV = -24.0;
const float BinWidth = 0.5;
// Minimum resolved metering aperture: 2x2 tiles of the 256x256 sample grid
// (Nyquist resolution limit of the meter). Sub-resolution point sources (stars,
// distant PSF Suns) are peeled off and handled smoothly by total-flux protection.
const float MeterSpotFraction = 4.0 / (256.0 * 256.0);
const float LowPercentile = 0.30;
const float HighPercentile = 0.95;
const float MaxScreenFluxRatio = 6.0 / 0.18;

vec2 encodeEV(float ev)
{
    float encoded = floor((ev + 40.0) * (65535.0 / 64.0) + 0.5);
    float high = floor(encoded / 256.0);
    return vec2(high, encoded - high * 256.0) / 255.0;
}

float smoothMin(float a, float b, float k)
{
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

void main(void)
{
    meterColor = vec4(0.0);
    vec4 stats = texelFetch(meterTex, ivec2(HistogramColumns, 0), 0);
    float weightedTotal = stats.r;
    float weightedLit = stats.g;
    float logWeightedFlux = stats.b;
    float peak = stats.a;
    if (weightedTotal <= 0.0)
    {
        fragColor = vec4(0.0);
        return;
    }

    float histogram[HistogramSize];
    for (int col = 0; col < HistogramColumns; ++col)
    {
        vec4 v = texelFetch(meterTex, ivec2(col, 0), 0);
        histogram[col * 4] = v.x;
        histogram[col * 4 + 1] = v.y;
        histogram[col * 4 + 2] = v.z;
        histogram[col * 4 + 3] = v.w;
    }

    // Constraint A: Subject trimmed log-mean weighted by CIE L* perceptual lightness
    // (L^(1/3)). Continuously peel off the brightest MeterSpotFraction of the frame
    // so unresolved point sources (distant Suns, stars) do not hijack surface metering,
    // while perceptual weighting lets small bright planets dominate a wide dim Milky Way.
    float subjectEV = maxEV;
    if (weightedLit > 0.0)
    {
        float spotArea = weightedTotal * MeterSpotFraction;
        float cumulativeTop = 0.0;
        float resolvedArea = 0.0;
        int topResolvedBin = -1;
        for (int i = HistogramSize - 1; i >= 0; --i)
        {
            float w = histogram[i];
            float keep = 0.0;
            if (w > 0.0)
            {
                float nextTop = cumulativeTop + w;
                if (nextTop > spotArea)
                {
                    keep = min(w, nextTop - spotArea);
                    if (topResolvedBin < 0)
                        topResolvedBin = i;
                    resolvedArea += keep;
                }
                cumulativeTop = nextTop;
            }
            histogram[i] = keep;
        }

        if (topResolvedBin >= 0 && resolvedArea > 0.0)
        {
            float refEV = MinimumHistogramEV + float(topResolvedBin) * BinWidth;
            float totalPerceptual = 0.0;
            for (int i = 0; i <= topResolvedBin; ++i)
            {
                float w = histogram[i];
                if (w > 0.0)
                {
                    float binEV = MinimumHistogramEV + float(i) * BinWidth;
                    float pw = w * exp2((binEV - refEV) * (1.0 / 3.0));
                    histogram[i] = pw;
                    totalPerceptual += pw;
                }
            }

            float lowThreshold = totalPerceptual * LowPercentile;
            float highThreshold = totalPerceptual * HighPercentile;
            float cumulative = 0.0;
            float trimmedLogSum = 0.0;
            float trimmedWeight = 0.0;
            for (int i = 0; i <= topResolvedBin; ++i)
            {
                float pw = histogram[i];
                if (pw <= 0.0)
                    continue;
                float segLow = max(cumulative, lowThreshold);
                float segHigh = min(cumulative + pw, highThreshold);
                if (segHigh > segLow)
                {
                    float take = segHigh - segLow;
                    float binEV = MinimumHistogramEV + float(i) * BinWidth;
                    trimmedLogSum += take * binEV;
                    trimmedWeight += take;
                }
                cumulative += pw;
            }

            if (trimmedWeight > 0.0)
            {
                float subjectLogLum = trimmedLogSum / trimmedWeight;
                float rawSubjectEV = clamp(log2(middleGray) - subjectLogLum, -39.0, maxEV);
                float resolvedBlend = smoothstep(0.0, spotArea, resolvedArea);
                subjectEV = mix(maxEV, rawSubjectEV, resolvedBlend);
            }
        }
    }

    // Constraint B: Smooth total-flux highlight protection. By the inverse-square law,
    // solar sensor flux scales identically to planetary radiance across all distances,
    // preventing a blazing near Sun from overwhelming a dim background without crushing
    // sunlit planets when both appear together.
    float targetEV = subjectEV;
    if (weightedLit > 0.0 && logWeightedFlux > -59.0)
    {
        float logMeanFlux = logWeightedFlux - log2(weightedTotal) - cameraEV;
        float maxScreenFlux = middleGray * MaxScreenFluxRatio;
        float fluxEV = log2(maxScreenFlux) - logMeanFlux;
        targetEV = smoothMin(subjectEV, fluxEV, 1.0);
    }
    targetEV = clamp(targetEV, -39.0, maxEV);
    // Keep headroom in the measurement attachment, independently of display adaptation.
    float meterEV = peak > 0.0
        ? clamp(cameraEV + log2(8.0 / peak), -39.0, maxEV) : maxEV;
    fragColor = vec4(peak >= 65504.0 ? vec2(0.0) : encodeEV(targetEV), encodeEV(meterEV));
}
