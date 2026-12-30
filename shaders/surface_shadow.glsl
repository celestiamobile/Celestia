#if CLOUD_MASK != 0
uniform sampler2D cloudShadowTex;
#endif

#ifdef SHADOW_MAP
uniform float shadowMapSize;
uniform sampler2DShadow shadowMapTex0;

#ifdef LOCAL_SHADOW
#include "localshadow.glsl"
#else
float calculateShadow(float normalLightCosine)
{
    float texelSize = 1.0 / shadowMapSize;
    float s = 0.0;
    float bias = max(0.005 * (1.0 - normalLightCosine), 0.0005);
    for (float y = -0.5; y <= 0.5; y += 1.0)
        for (float x = -0.5; x <= 0.5; x += 1.0)
            s += texture(shadowMapTex0, shadowTexCoord0.xyz + vec3(x * texelSize, y * texelSize, -bias));
    return s * 0.25;
}
#endif
#endif

#ifdef TERRAIN_SHADOWS
in vec4 terrainClearance;

float terrainVisibility()
{
    // Interpolate the two horizons independently, then fade their visibility.
    float weight = clamp(terrainClearance.z / max(terrainClearance.w, 1.0e-6), 0.0, 1.0);
    vec2 visibility = smoothstep(-terrainPenumbra, terrainPenumbra, terrainClearance.xy);
    return mix(visibility.x, visibility.y, weight);
}
#endif

vec3 surfaceShadow(int light, float cosine, inout vec3 sky)
{
    // External occluders affect both terms; the surface cosine and terrain
    // horizon affect only the direct beam.
#ifdef INDIRECT_LIGHT
    vec3 shadow = light == 0 ? vec3(1.0) : vec3(cosine);
#else
    vec3 shadow = vec3(cosine);
#if defined(TERRAIN_SHADOWS) && !defined(LOCAL_SHADOW)
    if ((TERRAIN_MASK & (1 << light)) != 0)
        shadow *= terrainVisibility();
#endif
#endif
#if RING_MASK != 0
    if ((RING_MASK & (1 << light)) != 0)
    {
        float coord = ringShadowTexCoord[light];
        if ((dot(position * ringScale, ringPlane.xyz) + ringPlane.w) * dot(light_direction[light], ringPlane.xyz) <= 0.0 &&
            coord >= 0.0 && coord <= 1.0)
            shadow *= 1.0 - textureLod(ringTex, vec2(coord, 0.0), ringShadowLOD[light]).a;
    }
#endif
#if CLOUD_MASK != 0
    if ((CLOUD_MASK & (1 << light)) != 0)
        shadow *= 1.0 - texture(cloudShadowTex, cloudShadowTexCoord).a * 0.75;
#endif
#if NUM_ECLIPSES > 0
    applyEclipses(light, position, shadow, false);
#endif
#ifdef INDIRECT_LIGHT
    if (light == 0)
    {
        sky *= shadow;
        shadow *= cosine;
    }
#if defined(TERRAIN_SHADOWS) && !defined(LOCAL_SHADOW)
    if ((TERRAIN_MASK & (1 << light)) != 0)
        shadow *= terrainVisibility();
#endif
#endif
#ifdef LOCAL_SHADOW
    if (light == 0)
    {
#ifdef TERRAIN_SHADOWS
        shadow *= min(terrainVisibility(), calculateShadow(cosNormalLightDir));
#elif defined(PARTICLE_DIFFUSE)
        shadow *= calculateShadow(1.0);
#else
        shadow *= calculateShadow(gl_FrontFacing ? cosNormalLightDir : -cosNormalLightDir);
#endif
    }
#endif
    return shadow;
}
