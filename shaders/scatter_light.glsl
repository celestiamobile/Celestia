#if (LIGHT == 0 && (ECLIPSES_0 > 0 || (RING_MASK & 1))) || (LIGHT == 1 && (ECLIPSES_1 > 0 || (RING_MASK & 2)))
#define ATM_SHADOWS
#endif
{
    vec3 atmEye = eyePosition;
#ifdef MESH_SCATTERING
    atmEye = atmosphereOrigin + atmosphereScale * eyePosition;
    // Limit cancellation in the shell intersection without changing the material view ray.
    if (dot(atmEye, atmEye) > 10000.0)
        atmEye = atmospherePosition + 100.0 * eyeDir;
#endif
    float rq = dot(atmEye, eyeDir);
    float qq = dot(atmEye, atmEye) - atmosphereRadius.y;
    float d = sqrt(max(rq * rq - qq, 0.0));
    vec3 atmEnter = atmEye + min(0.0, (-rq + d)) * eyeDir;
#ifdef DISPLACED_ATMOSPHERE
    vec3 atmLeave = atmospherePosition;
#else
    vec3 atmLeave = nposition;
#endif
#if defined(DISPLACED_ATMOSPHERE) || (defined(ATMOSPHERIC_LIGHTING) && defined(CLOUD_LIGHTING))
        // A peak or cloud above the shell can be in front of the air or beyond its far edge.
    if (dot(atmLeave, atmLeave) > atmosphereRadius.y)
        atmLeave = dot(atmLeave, eyeDir) >= 0.0 ? atmEnter : atmEye - max(0.0, rq + d) * eyeDir;
#endif
    float distAtm = length(atmEnter - atmLeave);
    vec3 viewDirection = -eyeDir;
    float inverseSegmentCount = 1.0 / float(atmosphereSegmentCount);
    float viewStartRadiusSq = dot(atmEnter, atmEnter);
    float viewStartProjection = dot(atmEnter, viewDirection);
    float viewStartRadius = sqrt(viewStartRadiusSq);
    float viewStartMu = viewStartProjection / viewStartRadius;
#ifdef SEPARATE_HEIGHTS
    vec3 mieScatteredLight = vec3(0.0);
    vec3 rayleighScatteredLight = vec3(0.0);
    vec3 mieExtinctionCoeff = max(mieExtinction, vec3(0.0));
    vec3 rayleighExtinctionCoeff = max(extinctionCoeff - mieExtinctionCoeff, vec3(0.0));
#else
    vec3 scatteredLight = vec3(0.0);
#endif
    vec3 lightColor = light_color[LIGHT];
    float cosTheta = dot(eyeDir, light_direction[LIGHT]);
    float phMie = (1.0 - mieK * mieK) / ((1.0 + mieK * cosTheta) * (1.0 + mieK * cosTheta));
    float phRayleigh = 0.75 * (1.0 + cosTheta * cosTheta);
#ifdef MULTIPLE_SCATTERING
#include "multiple_scattering.glsl"
#else
#include "single_scattering.glsl"
#endif
#ifdef SEPARATE_HEIGHTS
    vec3 integratedLight = lightColor * (phRayleigh * rayleighCoeff * rayleighScatteredLight + phMie * mieCoeff * mieScatteredLight);
#else
    vec3 integratedLight = (phRayleigh * rayleighCoeff + phMie * mieCoeff) * lightColor * scatteredLight;
#endif
    // The phase functions integrate to 4*pi; lightColor is irradiance/pi.
#ifdef MULTIPLE_SCATTERING
    integratedLight = 0.25 * (integratedLight + lightColor * indirectLight);
#elif LIGHT != 0 || defined(SCATTERING_FALLBACK)
    integratedLight *= 0.25;
#endif
#if LIGHT == 0
    scatterEx = ex;
    scatterColor = integratedLight;
#else
    scatterColor += reflectedWeight * integratedLight;
#endif
}
#undef ATM_SHADOWS
