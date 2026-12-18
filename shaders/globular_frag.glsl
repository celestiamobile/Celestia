uniform sampler2D starTex;
uniform highp float cameraExposure;
in vec4 color;
#ifdef CALIBRATED_LIGHTING
in vec2 starCoord;
#endif

void main(void)
{
#ifdef CALIBRATED_LIGHTING
    vec3 light = color.rgb * (color.a * exp(-0.5 * dot(starCoord, starCoord)));
    writeCalibratedLight(light, cameraExposure);
#else
    fragColor = vec4(color.rgb, color.a * texture(starTex, gl_PointCoord.xy).r);
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
#endif
}
