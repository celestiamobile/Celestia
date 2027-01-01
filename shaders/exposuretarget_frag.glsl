uniform highp sampler2D tex;
#include "exposureparams.glsl"

const int HistogramColumns = 16;
const int HistogramSize = 4 * HistogramColumns;
const float MinimumHistogramEV = -24.0;
const float BinWidth = 1.0;
// Minimum resolved metering aperture: 2x2 tiles of the 256x256 sample grid.
const float MeterSpotFraction = 4.0 / (256.0 * 256.0);
const float LowPercentile = 0.30;
const float HighPercentile = 0.95;
const float MaxScreenFluxRatio = 6.0 / 0.18;
const float DisplayWhite = 100.0; // Reference SDR white in cd/m².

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

// Soft threshold centered on one metering spot. Halving the area of a
// small highlight reduces its influence by four stops, without a cutoff.
float spotCoverage(float area, float spot)
{
    float ratio = area / spot;
    float squared = ratio * ratio;
    return squared * squared / (1.0 + squared * squared);
}

// Ward Larson, Rushmeier and Piatko, "A Visibility Matching Tone
// Reproduction Operator for High Dynamic Range Scenes" (1997).
// The threshold-versus-intensity fit uses log10 luminance in cd/m².
float thresholdEV(float luminanceEV)
{
    float x = luminanceEV / log2(10.0);
    float t;
    if (x < -3.94)
        t = -2.86;
    else if (x < -1.44)
        t = pow(0.405 * x + 1.6, 2.18) - 2.86;
    else if (x < -0.0184)
        t = x - 0.395;
    else if (x < 1.9)
        t = pow(0.249 * x + 0.65, 2.7) - 0.72;
    else
        t = x - 1.255;
    return t * log2(10.0);
}

void main(void)
{
    meterColor = vec4(0.0);
    vec4 stats = texelFetch(tex, ivec2(HistogramColumns, 0), 0);
    float logWeightedFlux = stats.b;
    float peak = stats.a;
    // Meter the subject and its white point with the same center weighting.
    float subjectEV = maxEV;
    float subjectProtection = 0.0;
    if (peak > 0.0)
    {
        float spotArea = weightedTotal * MeterSpotFraction;
        float unitEV = log2(radiancePerNit);
        float highlightEV = unitEV + log2(2.0e8);
        float highlightArea = 0.0;
        float cumulativeTop = 0.0;
        float totalPerceptual = 0.0;
        float histogram[HistogramSize];
        for (int col = HistogramColumns - 1; col >= 0; --col)
        {
            vec4 bins = texelFetch(tex, ivec2(col, 0), 0);
            for (int channel = 3; channel >= 0; --channel)
            {
                int i = col * 4 + channel;
                float w = bins[channel];
                histogram[i] = 0.0;
                if (w <= 0.0)
                    continue;

                float binEV = MinimumHistogramEV + float(i) * BinWidth;
                highlightArea += w * clamp(binEV - highlightEV + 1.0, 0.0, 1.0);
                float nextTop = cumulativeTop + w;
                // Outside the brightest spot, weight the subject by perceptual lightness.
                float keep = clamp(nextTop - spotArea, 0.0, w);
                histogram[i] = keep * exp2(binEV / 3.0);
                totalPerceptual += histogram[i];
                cumulativeTop = nextTop;
            }
        }

        if (totalPerceptual > 0.0)
        {
            float lowThreshold = totalPerceptual * LowPercentile;
            float highThreshold = totalPerceptual * HighPercentile;
            float cumulative = 0.0;
            float trimmedLogSum = 0.0;
            float trimmedWeight = 0.0;
            for (int i = 0; i < HistogramSize; ++i)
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
                // Limit compact highlights, restoring surface detail over four
                // doublings of apparent diameter (2 to 512 metering spots).
                float logSpots = log2(max(1.0, highlightArea / spotArea));
                float compact = 1.0 - smoothstep(1.0, 9.0, logSpots);
                subjectLogLum -= compact * max(subjectLogLum - highlightEV, 0.0);

                // Match visible contrast at half display white without lifting
                // a dark scene all the way to middle gray.
                float displayThresholdEV = thresholdEV(log2(DisplayWhite * 0.5));
                float sceneThresholdEV = thresholdEV(subjectLogLum - unitEV);
                float limitEV = displayThresholdEV - sceneThresholdEV
                                - log2(DisplayWhite) - unitEV + compensationEV;
                float rawSubjectEV = clamp(min(log2(middleGray) - subjectLogLum, limitEV), -39.0, maxEV);
                float resolvedBlend = smoothstep(spotArea, 2.0 * spotArea, cumulativeTop);
                subjectEV = mix(maxEV, rawSubjectEV, resolvedBlend);

                // Protect a broadly lit scene, fading out as the highlight
                // grows from 32 to 512 metering spots.
                float litFraction = exp2(stats.r) / weightedTotal;
                subjectProtection = smoothstep(0.25, 0.75, litFraction) * (1.0 - smoothstep(5.0, 9.0, logSpots));
            }
        }
        // Pool all highlights regardless of origin. At high DPI a single
        // point can cover more than the grid aperture.
        if (stats.g > -60.0)
        {
            float meanLight = exp2(stats.g - stats.r);
            float area = exp2(stats.r);
            float coverage = spotCoverage(area, max(spotArea, pointArea));
            float white = coverage * meanLight;
            if (white > 0.0)
                subjectEV = min(subjectEV, log2(middleGray / (white * whiteRadiance)));
        }
    }

    // Smooth total-flux highlight protection. By the inverse-square law,
    // solar sensor flux scales identically to planetary radiance across all distances,
    // preventing a blazing near Sun from overwhelming a dim background without crushing
    // sunlit planets when both appear together.
    float targetEV = subjectEV;
    if (logWeightedFlux > -59.0)
    {
        float logMeanFlux = logWeightedFlux - log2(weightedTotal) - cameraEV;
        float maxScreenFlux = middleGray * MaxScreenFluxRatio;
        float fluxEV = log2(maxScreenFlux) - logMeanFlux;
        targetEV = smoothMin(subjectEV, fluxEV, 1.0);
        // A compact highlight may cost a well-lit subject at most one stop.
        targetEV += subjectProtection * max(subjectEV - 1.0 - targetEV, 0.0);
    }
    targetEV = clamp(targetEV, -39.0, maxEV);
    // Keep headroom in the measurement attachment, independently of display adaptation.
    float meterEV = peak > 0.0
        ? clamp(cameraEV + log2(8.0 / peak), -39.0, maxEV) : maxEV;
    fragColor = vec4(peak >= 65504.0 ? vec2(0.0) : encodeEV(targetEV), encodeEV(meterEV));
}
