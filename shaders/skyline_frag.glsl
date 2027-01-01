#include "skyline.glsl"
#ifdef VERTEX_COLORS
in vec4 vertexColor;
#endif
#ifdef LINE_AS_TRIANGLES
in float lineU;
#endif

void main(void)
{
#ifdef VERTEX_COLORS
    fragColor = vertexColor;
#else
    fragColor = lineColor;
#endif
#ifdef LINE_AS_TRIANGLES
    float lineHalfPx = fwidth(lineU) * 0.5;
    fragColor.a *= 1.0 - smoothstep(lineEdge - lineHalfPx, lineEdge + lineHalfPx, abs(lineU));
#endif
    fragColor.rgb *= sceneScale;
    meterColor = vec4(0.0);
}
