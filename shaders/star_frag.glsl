#include "star.glsl"
uniform sampler2D starTex;
in vec4 color;
#ifdef BILLBOARD
in vec2 texCoord;
#endif

void main(void)
{
#ifdef BILLBOARD
    fragColor = texture(starTex, texCoord) * color;
#else
    fragColor = pointScale > 0.0 ? color : texture(starTex, gl_PointCoord) * color;
#endif
    fragColor.rgb *= exposure;
    meterColor = vec4(fragColor.rgb * meterScale, fragColor.a);
}
