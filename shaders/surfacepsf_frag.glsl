// SPDX-License-Identifier: GPL-2.0-or-later

uniform highp vec3 radiance;
uniform highp vec2 axis;
uniform highp vec2 across;
uniform highp float cosPhase;
uniform highp float radius;
uniform highp float extent;
in vec2 uv;

const float pi = 3.14159265;

// In sun-aligned coordinates each lit chord runs from -cos(phase)*x to x.
// Integrate the core across that interval with a smooth Gaussian CDF fit.
float core(vec2 p)
{
    const float sigma = 0.71122; // sqrt(0.65^2 + detector variance 1/12)
    float lo = max(-radius, p.y - 3.5 * sigma);
    float hi = min(radius, p.y + 3.5 * sigma);
    if (lo >= hi || abs(p.x) > radius + 3.5 * sigma)
        return 0.0;
    float stepY = (hi - lo) / 8.0;
    float sum = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float y = lo + (float(i) + 0.5) * stepY;
        float x = sqrt(max(0.0, radius * radius - y * y));
        vec2 d = (vec2(-cosPhase, 1.0) * x - p.x) / sigma;
        vec2 cdf = 1.0 / (1.0 + exp(-d * (1.5976 + 0.07056 * d * d)));
        float dy = (y - p.y) / sigma;
        sum += (cdf.y - cdf.x) * exp(-0.5 * dy * dy);
    }
    const float gaussianNorm = inversesqrt(2.0 * pi) / sigma;
    return sum * gaussianNorm * stepY / max(0.5 * (1.0 + cosPhase), 1.0e-6);
}

void main()
{
    vec2 delta = (2.0 * uv - 1.0) * extent;
    vec2 p = vec2(dot(delta, axis), dot(delta, across));
    // Match the centroid and variance of the lit region for the broad wing.
    const float semicircleCentroid = 4.0 / (3.0 * pi);
    float shift = semicircleCentroid * (1.0 - cosPhase);
    vec2 variance = vec2((1.0 - cosPhase + cosPhase * cosPhase) * 0.25 - shift * shift, 0.25);
    variance = 9.0 + 1.0 / 12.0 + variance * radius * radius;
    vec2 q = p - vec2(shift * radius, 0.0);
    float wing = 0.5 * radius * radius * inversesqrt(variance.x * variance.y)
                 * exp(-0.5 * dot(q / variance, q));
    fragColor = vec4(radiance * mix(core(p), wing, 0.01), 0.0);
    meterColor = vec4(0.0);
}
