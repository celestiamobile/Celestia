#ifdef NORMAL_TEXTURE
    vec3 T = normalize(tangent);
    vec3 bitangent = cross(N, T);
    mat3 toTangent = transpose(mat3(T, -bitangent, N));
#ifdef REGION_NORMAL
    vec3 n = regional;
    if (authored == 0.0)
#else
    vec3 n;
#endif
    {
#ifdef COMPRESSED_NORMAL_TEXTURE
        n.xy = texture(normTex, normTexCoord.st).ag * 2.0 - vec2(1.0);
        n.z = sqrt(max(0.0, 1.0 - n.x * n.x - n.y * n.y));
#else
        n = texture(normTex, normTexCoord.st).xyz * 2.0 - vec3(1.0);
#endif
#ifdef REGIONAL_SLOPES
        n = n * (1.0 - derived) + derived * (toTangent * slope);
#endif
    }
#ifdef VIEW_DEPENDENT
    vec3 eyeDirTan = toTangent * eyeDir;
#ifdef LUNAR_LAMBERT
    float NV = dot(n, normalize(eyeDirTan));
#endif
#endif
#elif !defined(PARTICLE_DIFFUSE) && (defined(VIEW_DEPENDENT) || defined(SCATTERING))
    float NV = dot(N, eyeDir);
#endif

#if NUM_LIGHTS > 0 && !defined(UNLIT)
    vec3 skyLight = vec3(0.0);
    for (int i = 0; i < NUM_LIGHTS; ++i)
    {
        vec3 transmission = vec3(1.0);
        vec3 sky = vec3(0.0);
#if defined(NEEDS_TRANSMISSION) || defined(INDIRECT_LIGHT)
        bool atmospheric = false;
#ifdef ATMOSPHERIC_LIGHTING
        atmospheric = i == 0;
#endif
#ifdef PLANETSHINE
        atmospheric = atmospheric || i == 1;
#endif
        if (atmospheric || i == 0)
        {
#include "surface_illumination.glsl"
        }
#endif
#ifndef PARTICLE_DIFFUSE
        vec3 L = light_direction[i];
#endif
#ifdef CLOUD_LIGHTING
        float twilight = max(0.0, (dot(N, L) + cloudHorizon) / (1.0 + cloudHorizon));
#endif
        float facing = 1.0;
#ifdef NORMAL_TEXTURE
        vec3 lightDirTan = toTangent * L;
        float NL = max(0.0, dot(lightDirTan, n));
        facing = clamp(lightDirTan.z * 8.0, 0.0, 1.0);
#ifdef REGIONAL_SLOPES
        facing = mix(facing, 1.0, derived);
#endif
#elif defined(PARTICLE_DIFFUSE)
        float NL = 1.0;
#elif defined(CLOUD_LIGHTING)
        float NL = twilight;
#else
        float NL = max(0.0, dot(N, L));
#ifdef REGION_NORMAL
        facing = mix(1.0, clamp(dot(nposition, L) * 8.0, 0.0, 1.0), authored);
#endif
#endif
        float cosine = NL * facing;
#ifdef LUNAR_LAMBERT
#ifdef NORMAL_TEXTURE
        float cosPhaseAngle = dot(eyeDirTan, lightDirTan);
#else
        float cosPhaseAngle = dot(eyeDir, L);
#endif
        // McEwen (1996), Lunar and Planetary Science 27, p. 841.
        float phaseAngle = degrees(acos(clamp(cosPhaseAngle, -1.0, 1.0)));
        float limb = 1.0 + phaseAngle * (-0.019 + phaseAngle * (0.242e-3 - phaseAngle * 1.46e-6));
        float weight = lunarLambert * max(limb, 0.0);
        cosine = mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), weight) * facing;
#endif
#if defined(CLOUD_LIGHTING) && defined(NORMAL_TEXTURE)
        cosine = max(cosine, twilight);
#endif
#ifdef NIGHT_TEXTURE
#ifdef NORMAL_TEXTURE
        totalLight += cosine * light_brightness[i];
#else
        totalLight += NL * facing * light_brightness[i];
#endif
#endif
#ifdef NORMAL_TEXTURE
        vec3 illum = cosine * surfaceShadow(i, 1.0, sky);
#else
        vec3 illum = surfaceShadow(i, cosine, sky);
#endif
#if defined(MESH_SCATTERING) && defined(TERRAIN_SCATTERING) && !defined(NORMAL_TEXTURE) && !defined(PARTICLE_DIFFUSE)
#define TERRAIN_MESH_SHADOW
#endif
#if defined(GLTF) || defined(TERRAIN_MESH_SHADOW)
#if defined(SHADOW_MAP) && !defined(LOCAL_SHADOW)
        if (i == 0)
            illum *= calculateShadow(gl_FrontFacing ? cosNormalLightDir : -cosNormalLightDir);
#endif
#endif
#ifdef GLTF
        diff.rgb += illum * light_diffuse[i] * transmission * gltfBRDF(N, eyeDir, L, base.rgb, mr.x, mr.y);
#else
        diff.rgb += illum * light_diffuse[i] * transmission;
#ifdef SPECULAR
#ifdef NORMAL_TEXTURE
        float NH = max(0.0, dot(n, normalize(eyeDirTan + lightDirTan)));
#else
        float NH = max(0.0, dot(N, normalize(light_halfVector[i])));
#endif
        // Zero shininess is a constant lobe, including at NH = 0 where pow(0, 0) is undefined.
        float highlight = shininess == 0.0 ? 1.0 : pow(NH, shininess);
        spec.rgb += illum * highlight * light_specular[i] * transmission;
#endif
#if defined(SHADOW_MAP) && !defined(LOCAL_SHADOW) && !defined(NORMAL_TEXTURE) && !defined(TERRAIN_MESH_SHADOW) && (defined(SPECULAR) || NUM_ECLIPSES || RING_MASK || CLOUD_MASK || TERRAIN_MASK)
        if (i == 0 && cosNormalLightDir > 0.0)
        {
            float coeff = calculateShadow(cosNormalLightDir);
            diff.rgb *= coeff;
#ifdef SPECULAR
            spec.rgb *= coeff;
#endif
        }
#endif
#endif
        skyLight += sky;
    }
#ifdef INDIRECT_LIGHT
#if defined(GLTF) && defined(MULTIPLE_SCATTERING)
    skyLight *= indirectColor;
#endif
    diff.rgb += skyLight;
#endif
#endif
