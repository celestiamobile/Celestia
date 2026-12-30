    const bool terrainView = TERRAIN_VIEW;
    COLUMN cachedViewColumn = chapmanToSpace(viewStartRadius, abs(viewStartMu), terrainView);
    COLUMN chord = COLUMN(0.0);
#ifdef SEPARATE_HEIGHTS
    float inverseHeight = min(mieH, rayleighH);
#else
    float inverseHeight = mieH;
#endif
#ifdef DUAL_SOURCE
    bool truncated = false;
    vec3 fullTransmission = vec3(1.0);
#endif
    // At the solid limb the ray suddenly extends to the far side of the
    // shell. If the tangent is already opaque, keep sampling the near side
    // as on the neighboring surface ray instead of doubling the step size.
    float shell = atmosphereRadius.x - atmosphereRadius.z;
    float impactSq = max(0.0, viewStartRadiusSq - viewStartProjection * viewStartProjection);
    float exitProjection = dot(atmLeave, viewDirection);
    if (viewStartProjection < 0.0 && exitProjection > 0.0)
    {
        chord = 2.0 * chapmanToSpace(sqrt(impactSq), 0.0, terrainView);
        COLUMN column = 0.5 * chord - cachedViewColumn;
#ifdef SEPARATE_HEIGHTS
        vec3 tangentTau = mieExtinctionCoeff * column.x + rayleighExtinctionCoeff * column.y;
#else
        vec3 tangentTau = extinctionCoeff * column;
#endif
    // Even a shallow shell must attenuate every channel before we skip the far side.
        float tauMin = min(tangentTau.r, min(tangentTau.g, tangentTau.b));
        float limit = max(9.0, shell * inverseHeight);
        float opaque = smoothstep(0.75 * limit, 1.25 * limit, tauMin);
#ifdef DUAL_SOURCE
        // A shell-to-shell ray is symmetric. From inside, only the far
        // boundary column is missing from the full chord calculation.
        truncated = opaque > 0.0;
        if (truncated)
        {
            COLUMN farColumn = qq < 0.0 ? chapmanToSpace(1.0, exitProjection, terrainView) : cachedViewColumn;
            COLUMN depth = max(chord - cachedViewColumn - farColumn, 0.0);
#ifdef SEPARATE_HEIGHTS
            fullTransmission = exp(-mieExtinctionCoeff * depth.x - rayleighExtinctionCoeff * depth.y);
#else
            fullTransmission = exp(-extinctionCoeff * depth);
#endif
        }
#endif
        exitProjection *= 1.0 - opaque;
    }
    vec3 transmission = vec3(1.0);
    vec3 indirectLight = vec3(0.0);
    float exitRadius = sqrt(impactSq + exitProjection * exitProjection);
    float bias = clamp((viewStartRadius - exitRadius) / shell, -1.0, 1.0);
#ifdef SEPARATE_HEIGHTS
    vec3 vertical = mieExtinctionCoeff / mieH + rayleighExtinctionCoeff / rayleighH;
#else
    vec3 vertical = extinctionCoeff / mieH;
#endif
#if LIGHT == 0 && !defined(ATMOSPHERE) && !defined(ATM_SHADOWS)
        // Away from either horizon, bound the slant depth by the vertical
        // column divided by the smaller cosine. Merge low-order samples
        // toward the optical midpoint only below unit optical depth.
    float incidence = min(dot(nposition, light_direction[0]), dot(nposition, eyeDir));
    float cutoff = max(0.25, max(vertical.r, max(vertical.g, vertical.b)));
    float thin = atmosphereSegmentCount <= 3 ? smoothstep(cutoff, 1.5 * cutoff, incidence) : 0.0;
#else
    const float thin = 0.0;
#endif
    // As the planet's shadow rises through the lower half of the shell,
    // distribute samples farther up the ray. Dense air retains t^3 spacing.
    float solarElevation = dot(atmEnter, light_direction[LIGHT]);
    // Inward rays concentrate samples near the surface or, for a dense grazing path,
    // nearer the middle. The minimum inward slope is 1/2 - inward^2/6.
    float thick = min(1.0, vertical.g);
    float inward = 1.5 * mix(1.0, max(0.0, dot(nposition, eyeDir)), thick);
    float twilight = sqrt(shell * atmosphereRadius.z);
    float day = (1.0 - thick) * smoothstep(-twilight, 0.0, solarElevation);
    vec2 spacing = bias * (bias > 0.0 ? vec2(1.0 + inward, -2.0) : vec2(1.0 - 0.5 * day, thick + 2.0 * day));
    float originProjection = viewStartProjection;
    float sampleOrigin = mix(originProjection, exitProjection, thin);
    float tangentSun = solarElevation + originProjection * cosTheta;
    int steps = thin == 1.0 ? 1 : atmosphereSegmentCount;
#if defined(ATMOSPHERE) && !defined(ATM_SHADOWS)
        // In dense air, merge the last two outward intervals. Place the
        // split near the geometric mean of scale height and mean free path,
        // increasing the distance with the fourth root of the slant factor.
        // Retain the full path resolution for high layers lit at twilight.
    float altitude = max(0.0, viewStartRadius - atmosphereRadius.z);
    float depthAtEye = vertical.g * exp(-altitude * inverseHeight);
    float dense = atmosphereSegmentCount == 3 ? smoothstep(2.0, 4.0, -bias * depthAtEye)
                                             * smoothstep(-1.5 * twilight, -twilight, solarElevation) : 0.0;
    float path = shell / max(shell, distAtm);
    float split = min(1.0, sqrt(1.5 * path * sqrt(path) / max(1.0, depthAtEye)) / (shell * inverseHeight));
    if (dense == 1.0)
        steps = 2;
#else
    const float dense = 0.0;
    const float split = 0.0;
#endif
    for (int i = 0; i < steps; ++i)
    {
        float t = float(i + 1) * inverseSegmentCount;
        float next = t + (spacing.x + spacing.y * t) * t * (1.0 - t);
        next = mix(next, i == 0 ? split : 1.0, dense);
        float viewEndProjection = mix(sampleOrigin, exitProjection, next);
        float viewEndRadius = sqrt(impactSq + viewEndProjection * viewEndProjection);
        float viewEndMu = viewEndProjection / viewEndRadius;
        COLUMN viewEndColumn = chapmanToSpace(viewEndRadius, abs(viewEndMu), terrainView);
        COLUMN depth = viewStartProjection < 0.0 && viewEndProjection > 0.0
            ? max(chord - cachedViewColumn - viewEndColumn, 0.0)
            : abs(cachedViewColumn - viewEndColumn);
        cachedViewColumn = viewEndColumn;
#ifdef SEPARATE_HEIGHTS
        vec3 tau = mieExtinctionCoeff * depth.x + rayleighExtinctionCoeff * depth.y;
        vec3 scatterDepth = mieCoeff * depth.x + rayleighCoeff * depth.y;
#else
        vec3 tau = extinctionCoeff * depth;
        vec3 scatterDepth = (mieCoeff + rayleighCoeff) * depth;
#endif
    // Approximate the centroid of exp(-a*x) on [0,1] without cancellation
    // in 1/a - 1/expm1(a). Match 1/2 - a/12 near zero and 1/a at depth.
    // For a thin exponential column the median lies ln(2) scale heights
    // above its dense end. Scale the slope by 1/ln(2) in that limit.
        float a = tau.g + (viewEndRadius - viewStartRadius) * inverseHeight * mix(1.0, 1.442695, thin);
        a *= 1.0 + dense / 3.0;
        float sampleFraction = 0.5 - 0.5 * a / (2.0 + sqrt(16.0 + a * a));
        float sampleProjection = mix(viewStartProjection, viewEndProjection, sampleFraction);
        rq = tangentSun - sampleProjection * cosTheta;
        float sampleRadiusSq = impactSq + sampleProjection * sampleProjection;
        vec3 sunVisibility = vec3(1.0);
#ifdef ATM_SHADOWS
        vec3 atmSamplePointSun = atmEnter + (sampleProjection - originProjection) * viewDirection;
#include "atmosphere_shadow.glsl"
#endif
    // Hillaire eq. 10: direct and diffuse sources share the analytic
    // integral. Planetary occlusion is already included in Psi_ms.
        float localRadius = sqrt(sampleRadiusSq);
        float localMu = rq / localRadius;
        vec2 uv = atmosphereUV(localRadius, localMu);
        vec4 psi = diffuseTransfer(uv);
        vec3 tr = exp(-tau);
        // The linear thin limit is a lower bound for the full integral.
        vec3 integral = max(1.0 - 0.5 * tau, (1.0 - tr) / max(tau, vec3(1.0e-3)));
        vec3 weight = sunVisibility * transmission * integral;
        transmission *= tr;
        indirectLight += psi.rgb * mix(1.0, phMie, psi.a) * scatterDepth * weight;
        vec3 direct = transmittanceToSun(localRadius, localMu) * weight;
#ifdef SEPARATE_HEIGHTS
        mieScatteredLight += direct * depth.x;
        rayleighScatteredLight += direct * depth.y;
#else
        scatteredLight += direct * depth;
#endif
        viewStartRadius = viewEndRadius;
        viewStartProjection = viewEndProjection;
    }
#ifdef DUAL_SOURCE
    vec3 ex = truncated ? fullTransmission : transmission;
#else
    vec3 ex = transmission;
#endif
