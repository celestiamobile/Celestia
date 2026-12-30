in vec4 v_Color;
in vec2 v_TexCoord0;
#ifdef POINT_SIZE
in float pointFade;
#endif
#ifdef DIFFUSE_TEXTURE
uniform sampler2D diffTex;
#endif
#ifdef CALIBRATED_EMISSION
uniform float emissiveScale;
uniform vec3 materialEmission;
#ifdef EMISSIVE_TEXTURE
uniform sampler2D emissiveTex;
#endif
#endif

void main()
{
    vec4 color = v_Color;
#ifdef POINT_SIZE
    vec2 uv = gl_PointCoord;
    color.a *= pointFade;
#elif defined(DIFFUSE_TEXTURE) || defined(EMISSIVE_TEXTURE)
    vec2 uv = v_TexCoord0;
#endif
#ifdef DIFFUSE_TEXTURE
    color *= texture(diffTex, uv);
#endif
#ifdef CALIBRATED_EMISSION
    color.rgb += materialEmission;
#ifdef EMISSIVE_TEXTURE
    color.rgb += texture(emissiveTex, uv).rgb;
#endif
    color.rgb *= emissiveScale;
#endif
    fragColor = color;
#include "exposure.glsl"
}
