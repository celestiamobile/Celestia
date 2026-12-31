uniform highp sampler2D tex;
#include "exposuresample.glsl"

void main(void)
{
    meterColor = vec4(0.0);
    fragColor = sampleTile(ivec2(gl_FragCoord.xy));
}
