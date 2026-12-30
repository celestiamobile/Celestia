layout(location = 0) in vec4 in_Position;
#ifdef VERTEX_COLORS
layout(location = 8) in vec4 in_Color;
out vec4 vertexColor;
#endif
#ifdef LINE_AS_TRIANGLES
layout(location = 10) in vec4 in_PositionNext;
layout(location = 11) in float in_ScaleFactor;
layout(location = 12) in float in_LineSide;
out float lineU;
#endif

void main(void)
{
#include "vertex_position.glsl"
#ifdef VERTEX_COLORS
    vertexColor = in_Color;
#endif
}
