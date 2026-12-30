#ifdef ATMOSPHERIC_LIGHTING
#define VIEW_COLUMN viewColumnToSpace
#define SUN_COLUMN solarColumn
#elif defined(MESH_SCATTERING)
#define VIEW_COLUMN viewColumnToSpace
#define SUN_COLUMN chapmanToSpace
#else
#define VIEW_COLUMN chapmanToSpace
#define SUN_COLUMN chapmanToSpace
#endif

vec3 scatterEx;
#ifdef TRANSMISSION_ONLY
{
    float rq = dot(eyePosition, eyeDir);
    float qq = dot(eyePosition, eyePosition) - atmosphereRadius.y;
    float d = sqrt(max(rq * rq - qq, 0.0));
    vec3 atmEnter = eyePosition + min(0.0, -rq + d) * eyeDir;
    vec3 viewDirection = -eyeDir;
    float enterRadius = max(length(atmEnter), 1.0e-6);
    float leaveRadius = max(length(nposition), 1.0e-6);
    COLUMN enterColumn = VIEW_COLUMN(enterRadius,
                                       dot(atmEnter, viewDirection) / enterRadius);
    COLUMN leaveColumn = VIEW_COLUMN(leaveRadius,
                                       dot(nposition, viewDirection) / leaveRadius);
    COLUMN opticalDepth = max(enterColumn - leaveColumn, 0.0);
#ifdef SEPARATE_HEIGHTS
        vec3 mieExtinctionCoeff = max(mieExtinction, vec3(0.0));
        vec3 rayleighExtinctionCoeff = max(extinctionCoeff - mieExtinctionCoeff, vec3(0.0));
        scatterEx = exp(-mieExtinctionCoeff * opticalDepth.x -
                        rayleighExtinctionCoeff * opticalDepth.y);
#else
    scatterEx = exp(-extinctionCoeff * opticalDepth);
#endif
}
#else
vec3 scatterColor;
#define LIGHT 0
#include "scatter_light.glsl"
#undef LIGHT
#ifdef PLANETSHINE
// Skip the second integral where sunlight overwhelms reflected light.
vec3 reflected = light_color[1];
float reflectedMax = max(reflected.r, max(reflected.g, reflected.b));
float directMax = max(scatterColor.r, max(scatterColor.g, scatterColor.b));
float reflectedWeight = 1.0 - smoothstep(32.0, 64.0, directMax / max(reflectedMax, 1.0e-30));
if (reflectedWeight > 0.0)
#define LIGHT 1
#include "scatter_light.glsl"
#undef LIGHT
#endif
#endif
