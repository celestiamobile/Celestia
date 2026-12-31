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
    highp float depth = texelFetch(depthTex, ivec2(gl_FragCoord.xy - viewOrigin), 0).r;
#ifdef REVERSE_Z
    if (gl_FragCoord.z < depth)
#else
    if (gl_FragCoord.z > depth)
#endif
        discard;
#endif
    meterColor = vec4(0.0);
}
