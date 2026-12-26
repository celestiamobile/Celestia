#include "skyline.glsl"
#ifdef LINE_AS_TRIANGLES
in float lineU;
#endif

void main(void)
{
    fragColor = lineColor;
#ifdef LINE_AS_TRIANGLES
    float lineHalfPx = fwidth(lineU) * 0.5;
    fragColor.a *= 1.0 - smoothstep(lineEdge - lineHalfPx, lineEdge + lineHalfPx, abs(lineU));
#endif
    meterColor = vec4(0.0);
}
