    vec3 atmStep = (atmLeave - atmEnter) * inverseSegmentCount;
    float stepLength = distAtm * inverseSegmentCount;
    vec3 segmentStart = atmEnter;
    float odAtm = 0.0;
#ifdef SEPARATE_HEIGHTS
    float rayleighOdAtm = 0.0;
#endif
    float planetRadiusSq = atmosphereRadius.z * atmosphereRadius.z;
    float shadowAngularWidth = min(0.2, sqrt(2.0 / (atmosphereRadius.z * mieH)));
    float shadowWidth = (atmosphereRadius.x + atmosphereRadius.z) * 0.5 * shadowAngularWidth;
    float atmosphereBoundaryGrazing = sqrt(1.5707963267948966 * atmosphereRadius.x * mieH);
    COLUMN cachedViewColumn = COLUMN(0.0);
    bool cachedViewInward = false;
    bool viewColumnValid = false;
#ifdef SEPARATE_HEIGHTS
    float mieBoundaryDensity = exp(min((atmosphereRadius.z - atmosphereRadius.x) * mieH, 0.0));
    float mieBoundaryColumnScale = (mieBoundaryDensity / mieH) * atmosphereBoundaryGrazing;
    float rayleighBoundaryGrazing = sqrt(1.5707963267948966 * atmosphereRadius.x * rayleighH);
    float rayleighBoundaryDensity = exp(min((atmosphereRadius.z - atmosphereRadius.x) * rayleighH, 0.0));
    float rayleighBoundaryColumnScale = (rayleighBoundaryDensity / rayleighH) * rayleighBoundaryGrazing;
#else
    vec3 invExtinction = 1.0 / max(extinctionCoeff, vec3(1.0e-18));
#endif
    for (int i = 0; i < atmosphereSegmentCount; ++i)
    {
        float viewEndProjection = viewStartProjection + stepLength;
        float viewEndRadiusSq = max(1.0e-12, viewStartRadiusSq + stepLength * (2.0 * viewStartProjection + stepLength));
        float viewEndRadius = sqrt(viewEndRadiusSq);
        float viewEndMu = viewEndProjection / viewEndRadius;
        bool viewInward = viewEndRadiusSq < viewStartRadiusSq;
        COLUMN viewStartColumn;
        if (viewColumnValid && viewInward == cachedViewInward)
            viewStartColumn = cachedViewColumn;
        else
            viewStartColumn = VIEW_COLUMN(viewStartRadius, viewInward ? -viewStartMu : viewStartMu);
        COLUMN viewEndColumn = VIEW_COLUMN(viewEndRadius, viewInward ? -viewEndMu : viewEndMu);
        COLUMN viewSegmentDepth = max(viewInward ? viewEndColumn - viewStartColumn : viewStartColumn - viewEndColumn, 0.0);
#ifdef SEPARATE_HEIGHTS
        float segmentDepth = viewSegmentDepth.x;
        float rayleighSegmentDepth = viewSegmentDepth.y;
#else
        float segmentDepth = viewSegmentDepth;
#endif
        cachedViewColumn = viewEndColumn;
        cachedViewInward = viewInward;
        viewColumnValid = true;
        vec3 atmSamplePointSun = segmentStart + atmStep * 0.5;
        rq = dot(atmSamplePointSun, light_direction[LIGHT]);
        float sampleRadiusSq = dot(atmSamplePointSun, atmSamplePointSun);
#ifdef ATMOSPHERIC_LIGHTING
        vec3 sunVisibility = vec3(solarVisibility(sampleRadiusSq, rq, shadowWidth));
#else
        float horizonDistance = sqrt(max(0.0, sampleRadiusSq - planetRadiusSq));
        vec3 sunVisibility = vec3(smoothstep(-shadowWidth, shadowWidth, rq + horizonDistance));
#endif
#ifdef ATM_SHADOWS
#include "atmosphere_shadow.glsl"
#endif
        if (any(greaterThan(sunVisibility, vec3(0.0))))
        {
            qq = sampleRadiusSq - atmosphereRadius.y;
            d = sqrt(max(rq * rq - qq, 0.0));
            float sampleRadius = sqrt(sampleRadiusSq);
            float sampleMu = rq / sampleRadius;
            float boundaryMu = d / atmosphereRadius.x;
            COLUMN sunColumn = SUN_COLUMN(sampleRadius, sampleMu);
            float odSun;
#ifdef SEPARATE_HEIGHTS
            float rayleighOdSun = max(0.0, sunColumn.y - chapmanFromAtmosphereBoundaryWithScaleHeight(boundaryMu, rayleighBoundaryColumnScale, rayleighBoundaryGrazing));
            odSun = max(0.0, sunColumn.x - chapmanFromAtmosphereBoundaryWithScaleHeight(boundaryMu, mieBoundaryColumnScale, atmosphereBoundaryGrazing));
            vec3 sampleTransmittance = exp(-mieExtinctionCoeff * (odAtm + odSun) - rayleighExtinctionCoeff * (rayleighOdAtm + rayleighOdSun));
            vec3 segmentTau = mieExtinctionCoeff * segmentDepth + rayleighExtinctionCoeff * rayleighSegmentDepth;
            vec3 segmentIntegral = (vec3(1.0) - exp(-segmentTau)) / max(segmentTau, vec3(1.0e-18));
            vec3 thinIntegral = vec3(1.0) - segmentTau * 0.5 + segmentTau * segmentTau * (1.0 / 6.0);
            vec3 thinMask = vec3(1.0) - step(vec3(1.0e-3), segmentTau);
            segmentIntegral = mix(segmentIntegral, thinIntegral, thinMask);
            mieScatteredLight += sampleTransmittance * (segmentDepth * segmentIntegral * sunVisibility);
            rayleighScatteredLight += sampleTransmittance * (rayleighSegmentDepth * segmentIntegral * sunVisibility);
#else
            odSun = max(0.0, sunColumn - chapmanFromAtmosphereBoundary(boundaryMu, atmosphereBoundaryGrazing));
            vec3 segmentTau = extinctionCoeff * segmentDepth;
            vec3 segmentIntegral = (vec3(1.0) - exp(-segmentTau)) * invExtinction;
            vec3 thinIntegral = segmentDepth * (vec3(1.0) - segmentTau * 0.5 + segmentTau * segmentTau * (1.0 / 6.0));
            vec3 thinMask = vec3(1.0) - step(vec3(1.0e-3), segmentTau);
            segmentIntegral = mix(segmentIntegral, thinIntegral, thinMask);
            vec3 sampleTransmittance = exp(-extinctionCoeff * (odAtm + odSun));
            scatteredLight += sampleTransmittance * (segmentIntegral * sunVisibility);
#endif
        }
        odAtm += segmentDepth;
#ifdef SEPARATE_HEIGHTS
        rayleighOdAtm += rayleighSegmentDepth;
#endif
        segmentStart += atmStep;
        viewStartRadiusSq = viewEndRadiusSq;
        viewStartProjection = viewEndProjection;
        viewStartRadius = viewEndRadius;
        viewStartMu = viewEndMu;
    }
#ifdef SEPARATE_HEIGHTS
    vec3 ex = exp(-mieExtinctionCoeff * odAtm - rayleighExtinctionCoeff * rayleighOdAtm);
#else
    vec3 ex = exp(-extinctionCoeff * odAtm);
#endif
