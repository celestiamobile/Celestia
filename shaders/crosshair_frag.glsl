uniform vec4 color;

#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
uniform highp vec2 viewOrigin;
#endif

void main(void)
{
#ifdef MULTISAMPLE_DEPTH
    if (gl_FragCoord.z > texelFetch(depthTex, ivec2(gl_FragCoord.xy - viewOrigin), 0).r)
        discard;
#endif
    fragColor = color;
    meterColor = vec4(0.0);
}
