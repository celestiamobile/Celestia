#ifdef GL_ES
precision highp sampler3D;
precision highp sampler2D;
#endif

uniform sampler3D galaxyVolume;
uniform sampler2D galaxySurface;
uniform sampler3D dustNoise;
uniform float     patternPhase;
#ifdef SINGLE_SAMPLE_DISK
const bool separableDisk = true;
const bool analyticElliptical = false;
#else
uniform bool      separableDisk;
uniform bool      analyticElliptical;
uniform int       samplingGrid;
#endif
uniform vec3      diskScaleHeights;
uniform vec3      catalogCenter;
uniform float     catalogScale;
uniform vec3      cameraGalaxy;
uniform mat3      eyeToGalaxy;
uniform vec3      volumeBounds;
uniform vec3      volumeSize;
uniform vec4      viewport;
uniform vec2      projectionScale;
uniform vec2      projectionOffset;
uniform bool      planeOrigin;
uniform vec2      rayCenter;
uniform float     planeDistance;
uniform float     radianceScale;
uniform float     logicalPixelArea;
uniform float     volumeWeight;
uniform highp float cameraExposure;
uniform vec2      pointCenter;
uniform float     pointSigma;
uniform vec3      pointFlux;
uniform highp int renderMode;
uniform vec2      clusterFractions;
uniform float     clusterWeight;
uniform vec2      halfResUvScale;
uniform vec2      halfResUvMax;
uniform vec2      halfResBorder;
uniform mat3      reprojection;
flat in vec2      batchCenter;
flat in vec3      batchFlux;
flat in float     batchSigma;
uniform int       maxSteps;
uniform float     pixelAngle;
uniform vec4      spheroidSigma[2];
uniform vec4      spheroidCoefficients[2];

const vec3 extinctionColor = vec3(0.76, 1.0, 1.34);

vec4
galaxyDensity(vec3 p, float mipLevel, vec3 invVerticalNorm, bool integrateBulge)
{
    if (!separableDisk)
        return textureLod(galaxyVolume, p / (2.0 * volumeBounds) + 0.5, mipLevel);
    float r2    = dot(p, p);
    float bulge = 0.0;
    if (!integrateBulge && r2 < volumeBounds.y * volumeBounds.y)
    {
        for (int i = 0; i < 2; ++i)
        {
            vec4 sigma = spheroidSigma[i];
            bulge += dot(spheroidCoefficients[i], exp(-0.5 * r2 / (sigma * sigma)));
        }
    }
    float absY = abs(p.y);
    if (absY > 12.0 * diskScaleHeights.x)
        return vec4(vec3(1.22, 1.0, 0.76) * bulge, 0.0);

    vec4 column = textureLod(galaxySurface, p.xz / (2.0 * volumeBounds.xz) + 0.5, mipLevel);
    // Coarse mip levels can spread light to the ray cylinder's edge.
    column *= 1.0 - smoothstep(0.92, 1.0, length(p.xz) / volumeBounds.x);
    column *= 1.0 - smoothstep(8.0, 12.0, absY / diskScaleHeights.x);
    if (dot(column, vec4(1.0)) <= 1.0e-6)
        return vec4(vec3(1.22, 1.0, 0.76) * bulge, 0.0);

    // Shift whole dust columns so the lanes wander without changing their integrated depth.
    float resolved = 1.0 - smoothstep(0.5, 2.5, mipLevel);
    // Ray steps diverge across pixels, so implicit texture derivatives are undefined.
    vec3 cloudOffset = patternPhase * vec3(0.73, 0.41, 0.59);
    float cloudHeight = textureLod(dustNoise, vec3(p.xz * 5.0, dot(p.xz, vec2(2.7, -1.9))) + cloudOffset, 0.0).r;
    float dustY = p.y - diskScaleHeights.z * resolved * 7.0 * (cloudHeight - 0.5);
    vec3  e     = exp(-vec3(absY, absY, abs(dustY)) / diskScaleHeights);
    vec3  sech2 = (4.0 * e / ((1.0 + e) * (1.0 + e))) * invVerticalNorm;
    // Break up repeated noise tiles along the bar without changing the dust midplane.
    vec3 coarseOffset = cloudOffset + (cloudHeight - 0.5) * vec3(0.65, -0.35, 0.8);
    float cloudCoarse = textureLod(dustNoise, p * vec3(10.0, 24.0, 10.0) + coarseOffset, 0.0).r;
    vec3 fineOffset = vec3(cloudHeight, cloudCoarse, cloudHeight - cloudCoarse);
    float cloudFine = mipLevel < 2.2 ? textureLod(dustNoise, p * vec3(32.0, 72.0, 32.0) + fineOffset, 0.0).r : cloudCoarse;
    float detail      = 0.55 * cloudCoarse + 0.45 * cloudFine;
    float knot        = smoothstep(0.45, 0.85, cloudFine);
    // Normalize modulation terms to unit mean over the 3D noise distribution.
    float starMod = (mix(0.4, 2.2, detail) + 1.8 * knot * knot) * 0.638;
    // Restore smooth diffuse emission where discrete clusters are faded out by angular size.
    vec2 volScale = 1.0 - clusterWeight * clusterFractions;
    vec3 light
        = vec3(1.22, 1.0, 0.76) * (column.r * sech2.x * mix(0.84, 1.14, detail) + bulge)
          + vec3(0.78, 1.0, 1.28) * (column.g * volScale.x) * sech2.y * starMod
          + vec3(1.75, 1.0, 1.12) * (column.b * volScale.y) * sech2.y * starMod;
    // Turbulent screen (Fischera & Dopita 2005). The offset gives unit
    // mean over the filtered noise field; fade before the fine octave drops.
    float clumping = exp(12.0 * (detail - 0.5631));
    float dust = column.a * sech2.z * mix(clumping, 1.0, smoothstep(0.5, 2.2, mipLevel));
    return vec4(light, dust);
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
pointPixel(vec2 center, float sigma)
{
    vec2  p     = gl_FragCoord.xy - center;
    float scale = 0.7071067811865475 / sigma;
    vec2  a     = (p - 0.5) * scale;
    vec2  b     = (p + 0.5) * scale;
    float weight = 0.25 * (erfApprox(b.x) - erfApprox(a.x)) * (erfApprox(b.y) - erfApprox(a.y));
#ifdef SURFACE_BRIGHTNESS
    // Match the projected area of the diffuse light replaced by this point.
    vec2 ndc = 2.0 * (center - viewport.xy) / viewport.zw - 1.0;
    vec2 plane = (ndc + projectionOffset) / projectionScale;
#ifdef FISHEYE_PROJECTION
    float theta = min(length(plane), 1.0) * 1.5707963267948966;
    weight *= theta > 0.000001 ? theta / sin(theta) : 1.0;
#else
    weight *= pow(1.0 + dot(plane, plane), 1.5);
#endif
#endif
    return weight;
}

bool
volumeSpan(vec3 origin, vec3 direction, vec3 bounds, float rayStart, out float entry, out float exit)
{
    entry = rayStart;
    exit  = 1.0e30;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (abs(direction[axis]) < 1.0e-12)
        {
            if (abs(origin[axis]) > bounds[axis])
                return false;
        }
        else
        {
            float a = (-bounds[axis] - origin[axis]) / direction[axis];
            float b = (bounds[axis] - origin[axis]) / direction[axis];
            entry   = max(entry, min(a, b));
            exit    = min(exit, max(a, b));
        }
    }
    return entry < exit;
}

vec3
integrateSpheroid(
    vec3  origin,
    vec3  direction,
    float t0,
    float t1)
{
    float a          = dot(direction, direction);
    float b          = dot(origin, direction);
    vec3 perpendicular = cross(origin, direction);
    float transverse = dot(perpendicular, perpendicular) / a;
    float chordSquared = volumeBounds.y * volumeBounds.y - transverse;
    if (chordSquared <= 0.0)
        return vec3(0.0);
    float halfChord = sqrt(chordSquared / a);
    float start = max(t0 + b / a, -halfChord);
    float end = min(t1 + b / a, halfChord);
    if (start >= end)
        return vec3(0.0);
    float light = 0.0;
    float pref  = sqrt(1.5707963267948966 / a);
    float halfA = sqrt(0.5 * a);
    for (int i = 0; i < 8; ++i)
    {
        float s     = spheroidSigma[i / 4][i % 4];
        float scale = halfA / s;
        float integ = max(0.0, erfApprox(end * scale) - erfApprox(start * scale));
        light += spheroidCoefficients[i / 4][i % 4] * exp(-0.5 * transverse / (s * s)) * s * pref * integ;
    }
    return vec3(1.22, 1.0, 0.76) * light;
}

vec3
integrateGalaxy(vec3 origin, vec3 direction, float rayStart)
{
    if (analyticElliptical)
        return integrateSpheroid(origin, direction, rayStart, 1.0e30);
    float entry, exit;
    if (!volumeSpan(origin, direction, volumeBounds, rayStart, entry, exit))
        return vec3(0.0);
    float dirLength = length(direction);
    float diskEntry = entry;
    float diskExit  = exit;
    vec3  light     = vec3(0.0);
    if (separableDisk)
    {
        float a = dot(direction.xz, direction.xz);
        if (a > 1.0e-12)
        {
            float b    = dot(origin.xz, direction.xz);
            float c    = dot(origin.xz, origin.xz) - volumeBounds.x * volumeBounds.x;
            float disc = b * b - a * c;
            if (disc <= 0.0)
                return vec3(0.0);
            float s = sqrt(disc);
            entry   = max(entry, (-b - s) / a);
            exit    = min(exit, (-b + s) / a);
            if (entry >= exit)
                return vec3(0.0);
        }
        else if (dot(origin.xz, origin.xz) >= volumeBounds.x * volumeBounds.x)
        {
            return vec3(0.0);
        }
        float diskHalf = min(volumeBounds.y, 12.0 * diskScaleHeights.x);
        diskEntry      = entry;
        diskExit       = exit;
        if (abs(direction.y) < 1.0e-12)
        {
            if (abs(origin.y) > diskHalf)
                return integrateSpheroid(origin, direction, entry, exit);
        }
        else
        {
            float ta  = (-diskHalf - origin.y) / direction.y;
            float tb  = (diskHalf - origin.y) / direction.y;
            diskEntry = max(entry, min(ta, tb));
            diskExit  = min(exit, max(ta, tb));
            if (diskEntry >= diskExit)
                return integrateSpheroid(origin, direction, entry, exit);
        }
        if (entry < diskEntry)
            light += integrateSpheroid(origin, direction, entry, diskEntry);
    }
    vec3  rate            = abs(direction) * volumeSize / (2.0 * volumeBounds);
    bool  insideDisk      = separableDisk && diskEntry == rayStart;
    int   steps           = insideDisk ? min(192, 2 * maxSteps + 32)
                                       : clamp(int(ceil((diskExit - diskEntry) * max(rate.x, max(rate.y, rate.z)))), 12, maxSteps);
    float ds              = (diskExit - diskEntry) / float(steps);
    bool  warped          = separableDisk && !insideDisk && abs(direction.y) * (diskExit - diskEntry) > 0.0001;
    float warpScale       = min(0.035, 2.0 * diskScaleHeights.z);
    float yFirst          = origin.y + direction.y * diskEntry;
    float first           = warped ? asinh(yFirst / warpScale) : 0.0;
    float last            = warped ? asinh((origin.y + direction.y * diskExit) / warpScale) : 0.0;
    float du              = warped ? (last - first) / float(steps) : 0.0;
    float expU            = warped ? exp(first) : 1.0;
    float invExpU         = warped ? 1.0 / expU : 1.0;
    float expDu           = warped ? exp(du) : 1.0;
    float invExpDu        = warped ? 1.0 / expDu : 1.0;
    float previous        = diskEntry;
    // Anchor interior samples to the observer. Redistributing every sample
    // as the midplane moves across the ray makes thin dust lanes shimmer.
    float nearSpan = 0.82 * min(1.0, 0.5 / max(abs(direction.y), 1.0e-6));
    float farSpan = 2.0 * length(volumeBounds);
    vec2 samplePixel = renderMode == 4 ? gl_FragCoord.xy - viewport.xy : gl_FragCoord.xy;
    float jitter;
    if (insideDisk)
    {
        jitter = 0.5;
    }
    else if (separableDisk)
    {
        // Stratify each 2x2 block, but vary its phase so magnified dust lanes
        // do not reveal a repeating diagonal pattern as the camera moves.
        vec3 h = fract(floor(samplePixel.xyx * 0.5) * vec3(0.1031, 0.1030, 0.0973));
        h += dot(h, h.yzx + 33.33);
        jitter = fract((h.x + h.y) * h.z + dot(mod(floor(samplePixel), 2.0), vec2(0.5, 0.25)));
    }
    else
    {
        jitter = fract(52.9829189 * fract(dot(samplePixel, vec2(0.06711056, 0.00583715))));
    }
    float mipScale        = dirLength * pixelAngle * volumeSize.x / (2.0 * volumeBounds.x);
    vec3  invVerticalNorm = 1.0 / max(4.0 * diskScaleHeights * tanh(min(vec3(volumeBounds.y) / (2.0 * diskScaleHeights), vec3(20.0))), vec3(1.0e-6));
    vec3  transmission    = vec3(1.0);
    for (int i = 0; i < 192; ++i)
    {
        if (i >= steps)
            break;
        float segmentStart = warped || insideDisk ? previous : diskEntry + float(i) * ds;
        float distance = segmentStart + jitter * ds;
        if (insideDisk)
        {
            if (previous >= diskExit)
                break;
            float u = float(i + 1) / float(steps);
            float u2 = u * u;
            float u4 = u2 * u2;
            // Keep fine spacing through the foreground, then cover the rest
            // of the bounding box without rescaling to the moving exit point.
            float next = min(diskExit, diskEntry + nearSpan * u + (farSpan - nearSpan) * u4 * u4 * u2);
            ds = next - previous;
            distance = previous + 0.5 * ds;
            previous = next;
        }
        else if (warped)
        {
            expU *= expDu;
            invExpU *= invExpDu;
            float next
                = i + 1 == steps ?
                      diskExit :
                      diskEntry + (warpScale * 0.5 * (expU - invExpU) - yFirst) / direction.y;
            ds       = max(next - previous, 0.0);
            distance = mix(previous, max(next, previous), jitter);
            previous = max(next, previous);
        }
        float mipLevel  = clamp(log2(max((distance - rayStart) * mipScale, 1.0)) - 0.75, 0.0, 6.0);
        vec3  p         = origin + direction * distance;
        // A long edge-on step can straddle the entire core. Integrate its emission
        // over the segment while retaining the disk's local extinction weight.
        bool integrateBulge = separableDisk && ds > spheroidSigma[0].x
                              && length(p) < 0.12 + ds;
        vec4 voxel = galaxyDensity(p, mipLevel, invVerticalNorm, integrateBulge);
        vec3  tau       = extinctionColor * (voxel.a * ds);
        vec3  attenuation = exp(-tau);
        vec3  weight      = mix(
            (1.0 - attenuation) / max(tau, vec3(0.000001)),
            1.0 - 0.5 * tau + tau * tau / 6.0,
            lessThan(tau, vec3(0.01)));
        vec3 emission = voxel.rgb * ds;
        if (integrateBulge)
            emission += integrateSpheroid(origin, direction, segmentStart, segmentStart + ds);
        if (catalogScale > 0.0)
        {
            // Approximate the V=11 catalog's resolved giant/dwarf light.
            float ratio = max(length(p - catalogCenter) * catalogScale, 1.0e-8);
            float limit = -1.50514997832 * log2(ratio);
            emission *= 0.45 * (1.0 + erfApprox(-limit * 0.47140452079))
                      + 0.05 * (1.0 + erfApprox((5.0 - limit) * 0.47140452079));
        }
        light += emission * transmission * weight;
        transmission *= attenuation;
        if (max(transmission.r, max(transmission.g, transmission.b)) < 0.004)
            break;
    }
    if (separableDisk && diskExit < exit && max(transmission.r, max(transmission.g, transmission.b)) > 0.004)
        light += transmission * integrateSpheroid(origin, direction, diskExit, exit);
    return light;
}

vec3
galaxyPixel(vec2 pixel)
{
    vec2  ndc   = 2.0 * (pixel - viewport.xy) / viewport.zw - 1.0;
    vec2  plane = (ndc + projectionOffset) / projectionScale;
    vec3  eyeRay;
    float solidAngle = 4.0 / (viewport.z * viewport.w * abs(projectionScale.x * projectionScale.y));
#ifdef FISHEYE_PROJECTION
    float radius = length(plane);
    if (radius > 1.0)
        return vec3(0.0);
    float theta = radius * 1.5707963267948966;
    eyeRay      = vec3(
        plane * (radius > 0.000001 ? sin(theta) / radius : 1.5707963267948966),
        -cos(theta));
    solidAngle *= 2.4674011002723395;
#ifndef SURFACE_BRIGHTNESS
    solidAngle *= theta > 0.000001 ? sin(theta) / theta : 1.0;
#endif
#else
    eyeRay = normalize(vec3(plane, -1.0));
#ifndef SURFACE_BRIGHTNESS
    solidAngle *= pow(1.0 + dot(plane, plane), -1.5);
#endif
#endif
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

void writeGalaxyLight(vec3 radiance)
{
    vec3 color = min(radiance * cameraExposure, vec3(65504.0));
#ifdef CONVERT_TO_SRGB
    color = mix(12.92 * color, 1.055 * pow(max(color, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055,
                step(vec3(0.0031308), color));
#endif
    fragColor = vec4(color, 1.0);
    meterColor = vec4(min(radiance * (cameraExposure * physicalLightScale), vec3(65504.0)), 1.0);
}

void
main(void)
{
#ifdef FISHEYE_PROJECTION
    if (length(gl_FragCoord.xy - viewport.xy - 0.5 * viewport.zw) > 0.5 * viewport.w)
    {
        fragColor = vec4(0.0);
        meterColor = vec4(0.0);
        return;
    }
#endif
    if (renderMode == 3)
    {
        vec2 ndc = 2.0 * (gl_FragCoord.xy - viewport.xy) / viewport.zw - 1.0;
        vec3 q = reprojection * vec3(ndc, 1.0);
        vec2 uv = halfResBorder + (0.5 * q.xy / q.z + 0.5) * halfResUvScale;
        float scale = radianceScale * logicalPixelArea;
#ifndef SURFACE_BRIGHTNESS
        // Only flux per pixel changes with the reprojected pixel's solid angle.
        scale /= q.z * q.z * q.z;
#endif
        vec3 radiance = texture(galaxySurface, min(uv, halfResUvMax)).rgb * scale;
        writeGalaxyLight(radiance);
        return;
    }
    if (renderMode == 2)
    {
        vec3 radiance = batchFlux * pointPixel(batchCenter, batchSigma);
        writeGalaxyLight(radiance);
        return;
    }
#ifdef SINGLE_SAMPLE_DISK
    vec3 radiance = galaxyPixel(gl_FragCoord.xy);
#else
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
        radiance += (renderMode == 1 ? batchFlux : pointFlux)
                    * (pointPixel(renderMode == 1 ? batchCenter : pointCenter, pointSigma)
                       * (1.0 - volumeWeight));
#endif
    if (renderMode == 4)
    {
        fragColor = vec4(min(radiance, vec3(65504.0)), 1.0);
        return;
    }
    writeGalaxyLight(radiance);
}
