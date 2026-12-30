#include "attributes.glsl"
out vec4 v_Color;

void main()
{
#ifdef ANIMATED_MESH
#include "animated_vertex.glsl"
#endif
    v_Color = in_Color;
#include "point_size.glsl"
#include "vertex_position.glsl"
}
