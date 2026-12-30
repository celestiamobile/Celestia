#if NUM_ECLIPSES > 0
// Eclipse uniforms are packed in light order, with no gaps for unshadowed lights.
const ivec4 eclipseCounts = ivec4(ECLIPSES_0, ECLIPSES_1, ECLIPSES_2, ECLIPSES_3);
const ivec4 eclipseOffsets = ivec4(0, ECLIPSES_0, ECLIPSES_0 + ECLIPSES_1,
                                   ECLIPSES_0 + ECLIPSES_1 + ECLIPSES_2);
uniform vec4 shadowTexGenS[NUM_ECLIPSES];
uniform vec4 shadowTexGenT[NUM_ECLIPSES];

vec2 shadowCenter(int j, vec3 p)
{
    return vec2(dot(vec4(p, 1.0), shadowTexGenS[j]), dot(vec4(p, 1.0), shadowTexGenT[j]));
}

#ifdef RINGS
uniform float shadowFalloff[NUM_ECLIPSES];
uniform float shadowMaxDepth[NUM_ECLIPSES];
#else
#include "eclipse.glsl"
uniform vec4 shadowGeometry[NUM_ECLIPSES];
uniform vec4 shadowSourceRadius[NUM_ECLIPSES];

void applyEclipses(int light, vec3 p, inout vec3 visibility, bool air)
{
    for (int k = 0; k < eclipseCounts[light]; ++k)
    {
        int j = eclipseOffsets[light] + k;
        if (air && shadowGeometry[j].z < 0.0)
            continue;
        visibility *= eclipseTransmission(shadowCenter(j, p), shadowGeometry[j],
                                          dot(vec4(p, 1.0), shadowSourceRadius[j]));
    }
}
#endif
#endif

#if RING_MASK != 0
uniform sampler2D ringTex;
uniform vec4 ringPlane;
uniform vec3 ringCenter;
uniform float ringRadius;
uniform float ringWidth;
uniform vec3 ringScale;
uniform float ringShadowLOD[NUM_LIGHTS];
#endif
