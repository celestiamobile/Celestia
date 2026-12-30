#ifndef PARTICLE_DIFFUSE
centroid STAGE_IO vec3 normal;
#endif
#if defined(NORMALIZED_POSITION) || RING_MASK != 0
#ifdef SCATTERING
centroid STAGE_IO vec3 position;
#else
STAGE_IO vec3 position;
#endif
#endif
#ifdef NORMAL_TEXTURE
STAGE_IO vec3 tangent;
#endif
#if defined(UNLIT) && defined(VERTEX_COLORS)
STAGE_IO vec4 diff;
#endif

#if NUM_TRANSFORMS > 0
#ifdef DIFFUSE_TEXTURE
STAGE_IO vec2 diffTexCoord;
#endif
#ifdef NORMAL_TEXTURE
STAGE_IO vec2 normTexCoord;
#endif
#ifdef SPECULAR_TEXTURE
STAGE_IO vec2 specTexCoord;
#endif
#ifdef NIGHT_TEXTURE
STAGE_IO vec2 nightTexCoord;
#endif
#ifdef EMISSIVE_TEXTURE
STAGE_IO vec2 emissiveTexCoord;
#endif
#ifdef OVERLAY_TEXTURE
STAGE_IO vec2 overlayTexCoord;
#endif
#ifdef GROUND_ALBEDO_TEXTURE
STAGE_IO vec3 groundTexCoord;
#endif
#elif defined(TEXTURED)
STAGE_IO vec2 diffTexCoord;
#define normTexCoord diffTexCoord
#define specTexCoord diffTexCoord
#define nightTexCoord diffTexCoord
#define emissiveTexCoord diffTexCoord
#define overlayTexCoord diffTexCoord
#endif

#if defined(REGION_SURFACE) || defined(REGION_NORMAL) || defined(REGION_ALBEDO)
uniform highp vec3 regionLoaded;
#endif
#ifdef REGIONAL_SLOPES
STAGE_IO float slopeCoverage;
#endif
#ifdef REGION_SURFACE
STAGE_IO vec2 regionUV0;
#endif
#ifdef REGION_NORMAL
STAGE_IO vec2 regionUV1;
#endif
#ifdef REGION_ALBEDO
STAGE_IO vec2 regionUV2;
#endif
#ifdef TERRAIN_SHADOWS
const float terrainPenumbra = 0.006;
#endif
#if RING_MASK != 0
STAGE_IO vec4 ringShadowTexCoord;
#endif
#if CLOUD_MASK != 0
STAGE_IO vec2 cloudShadowTexCoord;
#endif
#ifdef SHADOW_MAP
STAGE_IO vec4 shadowTexCoord0;
STAGE_IO float cosNormalLightDir;
#endif
