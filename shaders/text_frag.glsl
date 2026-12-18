in vec2 texCoord;
in vec4 color;

uniform sampler2D atlasTex;

#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
uniform highp vec2 viewOrigin;
#endif

void main(void)
{
    fragColor = vec4(color.rgb, texture(atlasTex, texCoord).r * color.a);
#ifdef MULTISAMPLE_DEPTH
    if (gl_FragCoord.z > texelFetch(depthTex, ivec2(gl_FragCoord.xy - viewOrigin), 0).r)
        discard;
#endif
    meterColor = vec4(0.0);
}
