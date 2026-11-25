#ifdef GL_ES
precision highp sampler3D;
precision highp sampler2D;
#endif

uniform sampler3D galaxyVolume;
uniform sampler2D galaxySurface;
uniform bool      separableDisk;
uniform vec3      diskScaleHeights;
uniform float     stellarCompletenessDistance;
uniform vec2      diskBulgeCoefficients;
uniform vec3      cameraGalaxy;
uniform mat3      eyeToGalaxy;
uniform vec3      volumeBounds;
uniform vec3      volumeSize;
uniform vec4      viewport;
uniform vec2      projectionScale;
uniform vec2      projectionOffset;
uniform bool      fisheye;
uniform bool      planeOrigin;
uniform vec2      rayCenter;
uniform float     planeDistance;
uniform float     radianceScale;
uniform float     logicalPixelArea;
uniform float     volumeWeight;
uniform float     visualGain;
uniform vec2      pointCenter;
uniform float     pointSigma;
uniform vec3      pointFlux;
uniform bool      pointBatch;
flat in vec2      batchCenter;
flat in vec3      batchFlux;
uniform int       maxSteps;
uniform int       samplingGrid;
uniform bool      analyticElliptical;
uniform vec3      ellipticalSigma;
uniform vec3      ellipticalCoefficients;
uniform vec3      ellipticalColor;

const vec3 extinctionColor = vec3(0.76, 1.0, 1.34);

float
diskVertical(float y, float height)
{
    return exp(-abs(y) / height) / (2.0 * height * (1.0 - exp(-volumeBounds.y / height)));
}

vec4
galaxyDensity(vec3 p, float stellarWeight)
{
    if (!separableDisk)
        return textureLod(galaxyVolume, p / (2.0 * volumeBounds) + 0.5, 0.0);
    vec4  column = textureLod(galaxySurface, p.xz / (2.0 * volumeBounds.xz) + 0.5, 0.0);
    vec2  sigma  = vec2(0.045, 0.14);
    float bulge  = dot(diskBulgeCoefficients, exp(-0.5 * dot(p, p) / (sigma * sigma)));
    bulge *= 1.0 - smoothstep(0.7, 0.95, length(p));
    vec3 light
        = stellarWeight
              * (vec3(1.22, 1.0, 0.76) * (column.r * diskVertical(p.y, diskScaleHeights.x) + bulge)
                 + vec3(0.78, 1.0, 1.28) * column.g * diskVertical(p.y, diskScaleHeights.y))
          + vec3(1.75, 1.0, 1.12) * column.b * diskVertical(p.y, diskScaleHeights.y);
    return vec4(light, column.a * diskVertical(p.y, diskScaleHeights.z));
}

float
erfApprox(float x)
{
    float t = 1.0 / (1.0 + 0.3275911 * abs(x));
    float p = (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t
               + 0.254829592)
              * t;
    return sign(x) * (1.0 - p * exp(-x * x));
}

float
pointPixel(vec2 center)
{
    vec2  p     = gl_FragCoord.xy - center;
    float scale = 0.7071067811865475 / pointSigma;
    vec2  a     = (p - 0.5) * scale;
    vec2  b     = (p + 0.5) * scale;
    return 0.25 * (erfApprox(b.x) - erfApprox(a.x)) * (erfApprox(b.y) - erfApprox(a.y));
}

bool
volumeSpan(vec3 origin, vec3 direction, float rayStart, out float entry, out float exit)
{
    entry = rayStart;
    exit  = 1.0e30;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (abs(direction[axis]) < 1.0e-12)
        {
            if (abs(origin[axis]) > volumeBounds[axis])
                return false;
        }
        else
        {
            float a = (-volumeBounds[axis] - origin[axis]) / direction[axis];
            float b = (volumeBounds[axis] - origin[axis]) / direction[axis];
            entry   = max(entry, min(a, b));
            exit    = min(exit, max(a, b));
        }
    }
    return entry < exit;
}

vec3
integrateGalaxy(vec3 origin, vec3 direction, float rayStart)
{
    if (analyticElliptical)
    {
        float a            = dot(direction, direction);
        float b            = dot(origin, direction);
        float discriminant = b * b - a * (dot(origin, origin) - 1.0);
        if (discriminant <= 0.0)
            return vec3(0.0);
        float entry = max(rayStart, (-b - sqrt(discriminant)) / a);
        float exit  = (-b + sqrt(discriminant)) / a;
        if (entry >= exit)
            return vec3(0.0);
        float transverse = max(0.0, dot(origin, origin) - b * b / a);
        float light      = 0.0;
        for (int i = 0; i < 3; ++i)
        {
            float sigma = ellipticalSigma[i];
            float scale = sqrt(0.5 * a) / sigma;
            float integral
                = max(0.0, erfApprox((exit + b / a) * scale) - erfApprox((entry + b / a) * scale));
            light += ellipticalCoefficients[i] * exp(-0.5 * transverse / (sigma * sigma)) * sigma
                     * sqrt(1.5707963267948966 / a) * integral;
        }
        return ellipticalColor * light;
    }
    float entry, exit;
    if (!volumeSpan(origin, direction, rayStart, entry, exit))
        return vec3(0.0);
    vec3  rate  = abs(direction) * volumeSize / (2.0 * volumeBounds);
    int   steps = clamp(int(ceil((exit - entry) * max(rate.x, max(rate.y, rate.z)))), 16, maxSteps);
    float ds    = (exit - entry) / float(steps);
    bool  warped       = separableDisk && abs(direction.y) * (exit - entry) > 0.0001;
    float warpScale    = min(0.035, 2.0 * diskScaleHeights.z);
    float first        = warped ? asinh((origin.y + direction.y * entry) / warpScale) : 0.0;
    float last         = warped ? asinh((origin.y + direction.y * exit) / warpScale) : 0.0;
    float previous     = entry;
    vec3  transmission = vec3(1.0);
    vec3  light        = vec3(0.0);
    for (int i = 0; i < 192; ++i)
    {
        if (i >= steps)
            break;
        float distance = entry + (float(i) + 0.5) * ds;
        if (warped)
        {
            float next
                = i + 1 == steps ?
                      exit :
                      (warpScale * sinh(mix(first, last, float(i + 1) / float(steps))) - origin.y)
                          / direction.y;
            ds       = next - previous;
            distance = (previous + next) * 0.5;
            previous = next;
        }
        float stellarWeight = 1.0;
        if (separableDisk && stellarCompletenessDistance > 0.0)
        {
            float ratio = max(
                (distance - rayStart) * length(direction) / stellarCompletenessDistance,
                0.00000001);
            float limit   = -5.0 * log(ratio) / log(10.0);
            stellarWeight = 0.45 * (1.0 + erfApprox(-limit / 2.12132034356))
                            + 0.05 * (1.0 + erfApprox((5.0 - limit) / 2.12132034356));
        }
        vec3 p           = origin + direction * distance;
        vec4 voxel       = galaxyDensity(p, stellarWeight);
        vec3 tau         = extinctionColor * (voxel.a * ds);
        vec3 attenuation = exp(-tau);
        vec3 weight      = mix(
            (1.0 - attenuation) / max(tau, vec3(0.000001)),
            1.0 - 0.5 * tau + tau * tau / 6.0,
            lessThan(tau, vec3(0.01)));
        light += voxel.rgb * transmission * weight * ds;
        transmission *= attenuation;
    }
    return light;
}

vec3
galaxyPixel(vec2 pixel)
{
    vec2  ndc   = 2.0 * (pixel - viewport.xy) / viewport.zw - 1.0;
    vec2  plane = (ndc + projectionOffset) / projectionScale;
    vec3  eyeRay;
    float solidAngle = 4.0 / (viewport.z * viewport.w * abs(projectionScale.x * projectionScale.y));
    if (fisheye)
    {
        float radius = length(plane);
        if (radius > 1.0)
            return vec3(0.0);
        float theta = radius * 1.5707963267948966;
        eyeRay      = vec3(
            plane * (radius > 0.000001 ? sin(theta) / radius : 1.5707963267948966),
            -cos(theta));
        solidAngle *= 2.4674011002723395 * (theta > 0.000001 ? sin(theta) / theta : 1.0);
    }
    else
    {
        eyeRay = normalize(vec3(plane, -1.0));
        solidAngle *= pow(1.0 + dot(plane, plane), -1.5);
    }
    vec3  origin   = cameraGalaxy;
    float rayStart = 0.0;
    if (planeOrigin)
    {
        // Start near the galaxy, not at a distant camera whose low bits cannot hold its structure.
        origin   = eyeToGalaxy * vec3((ndc - rayCenter) * planeDistance / projectionScale, 0.0);
        rayStart = planeDistance / eyeRay.z;
    }
    return integrateGalaxy(origin, eyeToGalaxy * eyeRay, rayStart)
           * (radianceScale * logicalPixelArea * solidAngle);
}

void
main(void)
{
    vec3 radiance = vec3(0.0);
    if (volumeWeight > 0.0)
    {
        for (int y = 0; y < 16; ++y)
        {
            if (y >= samplingGrid)
                break;
            for (int x = 0; x < 16; ++x)
            {
                if (x >= samplingGrid)
                    break;
                vec2 offset = (vec2(float(x), float(y)) + 0.5) / float(samplingGrid) - 0.5;
                radiance += galaxyPixel(gl_FragCoord.xy + offset);
            }
        }
        radiance *= volumeWeight / float(samplingGrid * samplingGrid);
    }
    if (volumeWeight < 1.0)
        radiance += (pointBatch ? batchFlux : pointFlux)
                    * (pointPixel(pointBatch ? batchCenter : pointCenter) * (1.0 - volumeWeight));
    float exposure = 1.0;
#ifdef CAMERA_EXPOSURE
    exposure = cameraExposure;
#endif
    fragColor  = vec4(min(radiance * (exposure * visualGain), vec3(65504.0)), 1.0);
    meterColor = vec4(min(radiance * (exposure * physicalLightScale), vec3(65504.0)), 1.0);
}
