in vec4 v_Color;
#ifdef DIFFUSE_TEXTURE
uniform sampler2D diffTex;
#endif

void main()
{
    fragColor = v_Color;
#ifdef DIFFUSE_TEXTURE
    fragColor *= texture(diffTex, gl_PointCoord);
#endif
#include "exposure.glsl"
}
