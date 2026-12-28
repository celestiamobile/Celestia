#define STAGE_IO out
#include "surface_io.glsl"
#include "lights.glsl"
#ifdef TERRAIN
uniform vec4 regionTransform0, regionTransform1, regionTransform2;
#include "terrain.glsl"
#else
#include "attributes.glsl"
#endif

uniform float texCoordOffset;
#if NUM_TRANSFORMS > 0
uniform vec4 texCoordTransform[NUM_TRANSFORMS];

vec2 transformUV(int index, vec2 uv)
{
    return texCoordTransform[index].st + texCoordTransform[index].pq * uv;
}
#endif
#if RING_MASK != 0
uniform float ringWidth, ringRadius;
uniform vec4 ringPlane;
uniform vec3 ringCenter, ringScale;
#endif
#if CLOUD_MASK != 0
uniform float cloudShadowTexOffset;
#endif
#if defined(SHADOW_MAP) && !defined(LOCAL_MESH_RECEIVER)
uniform mat4 ShadowMatrix0;
#endif

void main()
{
#ifdef ANIMATED_MESH
#include "animated_vertex.glsl"
#elif defined(TERRAIN)
#include "terrain_inputs.glsl"
#endif
#ifndef PARTICLE_DIFFUSE
    normal = in_Normal;
#endif
#if defined(NORMALIZED_POSITION) || RING_MASK != 0
    position = in_Position.xyz;
#endif
#ifdef NORMAL_TEXTURE
    tangent = in_Tangent;
#endif
#ifdef GLTF
#include "gltf_vertex.glsl"
#endif
#if defined(UNLIT) && defined(VERTEX_COLORS)
    diff = in_Color;
#endif
#ifdef SHADOW_MAP
#ifdef PARTICLE_DIFFUSE
    cosNormalLightDir = 1.0;
#else
    cosNormalLightDir = dot(in_Normal, light_direction[0]);
#endif
#ifdef LOCAL_MESH_RECEIVER
    // Interpolate in object space so thin triangles stay on their own shadow plane.
    shadowTexCoord0 = vec4(in_Position.xyz, 1.0);
#elif defined(LOCAL_SHADOW)
#ifdef TERRAIN
    shadowTexCoord0 = ShadowMatrix0 * vec4(terrainOffset, 1.0);
#else
    shadowTexCoord0 = ShadowMatrix0 * vec4(in_Position.xyz, 1.0);
#endif
    shadowTexCoord0.xyz -= vec3(0.5);
#else
    shadowTexCoord0 = ShadowMatrix0 * vec4(in_Position.xyz, 1.0);
#endif
#endif

    // Transforms follow the mesh's texture order. Only cloud layers use the offset.
#if NUM_TRANSFORMS > 0
    int slot = 0;
#ifdef DIFFUSE_TEXTURE
    diffTexCoord = transformUV(slot++, in_TexCoord0.st) + vec2(texCoordOffset, 0.0);
#endif
#ifdef NORMAL_TEXTURE
    normTexCoord = transformUV(slot++, in_TexCoord0.st) + vec2(texCoordOffset, 0.0);
#endif
#ifdef SPECULAR_TEXTURE
    specTexCoord = transformUV(slot++, in_TexCoord0.st);
#endif
#ifdef NIGHT_TEXTURE
    nightTexCoord = transformUV(slot++, in_TexCoord0.st);
#endif
#ifdef EMISSIVE_TEXTURE
    emissiveTexCoord = transformUV(slot++, in_TexCoord0.st);
#endif
#ifdef OVERLAY_TEXTURE
    overlayTexCoord = transformUV(slot++, in_TexCoord0.st);
#endif
#ifdef GROUND_ALBEDO_TEXTURE
    groundTexCoord = vec3(transformUV(slot, in_TexCoord0.st), sign(texCoordTransform[slot].z));
    ++slot;
#endif
#elif defined(TEXTURED)
    diffTexCoord = in_TexCoord0.st;
    diffTexCoord.x += texCoordOffset;
#endif

#if RING_MASK != 0
    // Keep coordinates continuous across the ring plane. Reject backwards
    // intersections in the fragment shader instead.
    vec3 ringPosition = in_Position.xyz * ringScale;
    float planeDistance = -(dot(ringPosition, ringPlane.xyz) + ringPlane.w);
    for (int i = 0; i < NUM_LIGHTS; ++i)
    {
        if ((RING_MASK & (1 << i)) == 0)
            continue;
        float distanceToRing = planeDistance / dot(light_direction[i], ringPlane.xyz);
        vec3 projected = ringPosition + light_direction[i] * distanceToRing;
        ringShadowTexCoord[i] = (length(projected - ringCenter) - ringRadius) * ringWidth;
    }
#endif
#if CLOUD_MASK != 0
#if NUM_TRANSFORMS > 0
    cloudShadowTexCoord = transformUV(slot, in_TexCoord0.st) + vec2(cloudShadowTexOffset, 0.0);
#else
    cloudShadowTexCoord = in_TexCoord0.st + vec2(cloudShadowTexOffset, 0.0);
#endif
#endif
#include "point_size.glsl"
#include "vertex_position.glsl"
}
