#include "attributes.glsl"

uniform float opacity;
// Emissive materials use light zero for the material color.
uniform vec3 light_diffuse[1];
#if NUM_TRANSFORMS > 0
uniform vec4 texCoordTransform[NUM_TRANSFORMS];
#endif
out vec4 v_Color;
out vec2 v_TexCoord0;

void main()
{
#ifdef ANIMATED_MESH
#include "animated_vertex.glsl"
#endif
#if !defined(POINT_SIZE) && (defined(DIFFUSE_TEXTURE) || defined(EMISSIVE_TEXTURE))
#if NUM_TRANSFORMS > 0
    v_TexCoord0 = texCoordTransform[0].st + texCoordTransform[0].pq * in_TexCoord0.st;
#else
    v_TexCoord0 = in_TexCoord0.st;
#endif
#endif
#ifdef VERTEX_COLORS
    v_Color = vec4(in_Color.rgb, opacity);
#else
    v_Color = vec4(light_diffuse[0], opacity);
#endif
#include "point_size.glsl"
#include "vertex_position.glsl"
}
