flat in highp vec4 markerColor;
#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
#endif

void main(void)
{
#ifdef MULTISAMPLE_DEPTH
    highp float depth = texelFetch(depthTex, ivec2(gl_FragCoord.xy - viewOrigin.xy), 0).r;
#ifdef REVERSE_Z
    if (gl_FragCoord.z < depth)
#else
    if (gl_FragCoord.z > depth)
#endif
        discard;
#endif
    fragColor = markerColor;
    meterColor = vec4(0.0);
}
