#define STAGE_IO in
#include "surface_io.glsl"
#include "lights.glsl"
#include "shadows.glsl"
#include "surface_shadow.glsl"
#ifdef SCATTERING
#include "scattering.glsl"
#endif
#ifdef GLTF
#include "gltf.glsl"
#endif

uniform vec3 eyePosition;
uniform vec3 ambientColor;
uniform float opacity;
#ifdef SPECULAR
uniform float shininess;
#endif
#ifdef LUNAR_LAMBERT
uniform float lunarLambert;
#endif
#ifdef CLOUD_LIGHTING
uniform float cloudHorizon;
#endif
#ifdef SURFACE_PSF
uniform vec2 meshWeights;
#endif
#ifdef CALIBRATED_EMISSION
uniform float emissiveScale;
#endif
#ifdef SURFACE_EMISSION
uniform float nightEmissiveScale, materialEmissiveScale;
uniform vec3 materialEmission;
#endif
#ifdef POINT_SIZE
in float pointFade;
#endif
#ifdef LINE_AS_TRIANGLES
in float lineU;
uniform float lineEdge;
#endif
#ifdef DIFFUSE_TEXTURE
uniform sampler2D diffTex;
#elif defined(REGION_SURFACE)
uniform vec3 uncoveredColor;
#endif
#ifdef NORMAL_TEXTURE
uniform sampler2D normTex;
#endif
#ifdef SPECULAR_TEXTURE
uniform sampler2D specTex;
#endif
#ifdef NIGHT_TEXTURE
uniform sampler2D nightTex;
#endif
#ifdef EMISSIVE_TEXTURE
uniform sampler2D emissiveTex;
#endif
#ifdef OVERLAY_TEXTURE
uniform sampler2D overlayTex;
#endif
#ifdef GROUND_ALBEDO_TEXTURE
uniform sampler2D groundAlbedoTex;
#endif
#ifdef REGION_SURFACE
uniform sampler2D regionTex0;
#endif
#ifdef REGION_NORMAL
uniform sampler2D regionTex1;
#endif
#ifdef REGION_ALBEDO
uniform sampler2D regionTex2;
#endif
#if defined(REGION_SURFACE) && defined(DISPLACED_ATMOSPHERE) && defined(SCATTERING) && defined(MULTIPLE_SCATTERING) && NUM_LIGHTS > 0
#define REGIONAL_WATER
#include "regional_water.glsl"
#endif

void main()
{
#ifdef LOCAL_MESH_RECEIVER
    // Derivatives must precede the glTF alpha-mask discard.
    shadowDx = dFdx(shadowTexCoord0.xyz);
    shadowDy = dFdy(shadowTexCoord0.xyz);
#endif
#if defined(GLTF) && defined(ANIMATED_MESH)
    vec3 faceNormal = cross(dFdx(position), dFdy(position));
    vec3 N = normalize(dot(normal, normal) > 0.0 ? normal : (gl_FrontFacing ? faceNormal : -faceNormal));
#elif !defined(PARTICLE_DIFFUSE)
    vec3 N = normalize(normal);
#endif
#ifdef DISPLACED_ATMOSPHERE
#ifdef MESH_SCATTERING
    vec3 atmospherePosition = position / modelUnitsPerRadius;
#else
    vec3 atmospherePosition = position;
#endif
    vec3 nposition = normalize(atmospherePosition);
#elif defined(NORMALIZED_POSITION)
    vec3 nposition = normalize(position);
#endif
#ifdef REGION_NORMAL
#include "regional_normal.glsl"
#endif
#ifndef UNLIT
    vec4 diff = vec4(ambientColor, opacity);
#elif !defined(VERTEX_COLORS)
    vec4 diff = vec4(1.0);
#endif
#ifdef SPECULAR
    vec4 spec = vec4(0.0);
#endif
#ifdef NIGHT_TEXTURE
    float totalLight = 0.0;
#endif
#ifdef GLTF
#include "gltf_surface.glsl"
#ifdef CALIBRATED_EMISSION
    diff.rgb = base.rgb + emission;
#endif
#endif
#ifdef DISPLACED_ATMOSPHERE
    vec3 eyeDir = normalize(eyePosition - atmospherePosition);
#elif defined(GLTF)
    vec3 eyeDir = normalize(eyePosition - position);
#elif defined(VIEW_DEPENDENT) || defined(SCATTERING)
    vec3 eyeDir = normalize(eyePosition - nposition);
#endif
#ifdef REGIONAL_WATER
    vec3 directSun = vec3(0.0);
    float water = 0.0;
#endif
#include "surface_lighting.glsl"

#ifdef DIFFUSE_TEXTURE
#ifdef POINT_SIZE
    vec4 color = texture(diffTex, gl_PointCoord);
#else
    vec4 color = texture(diffTex, diffTexCoord.st);
#endif
#elif defined(REGION_SURFACE)
    vec4 color = vec4(uncoveredColor, 1.0);
#else
    vec4 color = vec4(1.0);
#endif
#ifdef POINT_SIZE
    color.a *= pointFade;
#endif
#ifdef REGION_SURFACE
    if (regionLoaded.x > 0.0)
    {
        vec4 regionalColor = texture(regionTex0, regionUV0);
        color.rgb = regionalColor.rgb;
#ifdef REGIONAL_WATER
        water = 1.0 - regionalColor.a;
#endif
    }
#endif
#ifdef OVERLAY_TEXTURE
    vec4 overlayColor = texture(overlayTex, overlayTexCoord.st);
#if defined(REGION_SURFACE) && !defined(DIFFUSE_TEXTURE)
    overlayColor.rgb *= uncoveredColor;
#endif
    color.rgb = mix(color.rgb, overlayColor.rgb, overlayColor.a);
#endif
#ifndef SPECULAR
    fragColor = color * diff;
#elif defined(SPECULAR_IN_DIFFUSE_ALPHA)
    fragColor = vec4(color.rgb, 1.0) * diff + color.a * spec;
#elif defined(SPECULAR_TEXTURE)
    fragColor = color * diff + texture(specTex, specTexCoord.st) * spec;
#else
    fragColor = color * diff + spec;
#endif
#ifdef REGIONAL_WATER
    if (regionLoaded.x > 0.0)
    {
        float footprint = max(length(dFdx(atmospherePosition)), length(dFdy(atmospherePosition)));
        if (water > 0.0)
        {
            vec3 radiance = waterRadiance(atmospherePosition, N, eyeDir, footprint, color.rgb * diff.rgb, directSun);
            fragColor.rgb = mix(fragColor.rgb, radiance, water);
        }
    }
#endif
#ifdef NIGHT_TEXTURE
    totalLight = clamp(1.0 - totalLight, 0.0, 1.0);
    totalLight = totalLight * totalLight * totalLight * totalLight;
#ifdef SURFACE_EMISSION
    fragColor.rgb += texture(nightTex, nightTexCoord.st).rgb * (totalLight * nightEmissiveScale);
#else
    fragColor += texture(nightTex, nightTexCoord.st) * totalLight;
#endif
#endif
#ifdef SURFACE_EMISSION
    fragColor.rgb += materialEmission;
#endif
#ifdef EMISSIVE_TEXTURE
#ifdef SURFACE_EMISSION
    fragColor.rgb += texture(emissiveTex, emissiveTexCoord.st).rgb * materialEmissiveScale;
#else
    fragColor += texture(emissiveTex, emissiveTexCoord.st);
#endif
#endif
#ifdef SCATTERING
#if defined(CLOUD_LIGHTING) && defined(ATMOSPHERIC_LIGHTING)
    if (atmosphereRadius.x > 1.0 || dot(eyePosition, eyePosition) < 1.0)
#elif defined(DISPLACED_ATMOSPHERE)
    // Beyond the far boundary the depth-tested shell owns the full ray.
    if (hasAtmosphereShell == 0 || dot(atmospherePosition, atmospherePosition) <= atmosphereRadius.y)
#endif
    {
#include "scatter_integral.glsl"
        fragColor.rgb = fragColor.rgb * scatterEx + scatterColor;
    }
#endif
#ifdef STAR
    fragColor.rgb *= 1.0 - vec3(1.0 - NV) * vec3(0.56, 0.61, 0.72);
#endif
#ifdef LINE_AS_TRIANGLES
    float lineHalfPx = fwidth(lineU) * 0.5;
    fragColor.a *= 1.0 - smoothstep(lineEdge - lineHalfPx, lineEdge + lineHalfPx, abs(lineU));
#endif
#ifdef CALIBRATED_EMISSION
    fragColor.rgb *= emissiveScale;
#endif
#ifdef SURFACE_PSF
    vec3 ambient = color.rgb * ambientColor;
    writeMeterColor(vec4(mix(ambient, fragColor.rgb, meshWeights.y) * cameraExposure, fragColor.a));
    fragColor.rgb = mix(ambient, fragColor.rgb, meshWeights.x) * cameraExposure;
#else
#include "exposure.glsl"
#endif
}
