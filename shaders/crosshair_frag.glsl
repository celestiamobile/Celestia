#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
#endif

void main(void)
{
#ifdef MULTISAMPLE_DEPTH
    if (gl_FragCoord.z > texelFetch(depthTex, ivec2(gl_FragCoord.xy - viewOrigin.xy), 0).r)
        discard;
#endif
    fragColor = color;
    meterColor = vec4(0.0);
}
