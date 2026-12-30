#include "lights.glsl"

layout(location = 0) in vec4 in_Position;
layout(location = 2) in vec4 in_TexCoord0;
uniform float ringWidth, ringRadius;
#ifdef SCREEN_RING
uniform float ringPass;
#endif
out vec3 position;
#if NUM_ECLIPSES > 0
out vec4 shadowDepths;
#endif
#ifdef DIFFUSE_TEXTURE
out vec2 diffTexCoord;
#endif

void main()
{
#ifdef SCREEN_RING
    if (ringPass > 0.5)
    {
        gl_Position = vec4(in_Position.xyz, 1.0);
        return;
    }
#endif
#ifdef DIFFUSE_TEXTURE
    diffTexCoord = in_TexCoord0.st;
#endif
    position = in_Position.xyz * (ringRadius + ringWidth * in_TexCoord0.s);
#if NUM_ECLIPSES > 0
    for (int i = 0; i < NUM_LIGHTS; ++i)
        shadowDepths[i] = dot(position, light_direction[i]);
#endif
    set_vp(vec4(position, 1.0));
#ifdef SCREEN_RING
    gl_Position.z = 0.0;
#endif
}
