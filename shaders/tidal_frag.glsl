uniform sampler2D tidalTex;
uniform highp float cameraExposure;
#ifdef CALIBRATED_LIGHTING
uniform vec3 kingProfile;
#endif

in vec2 texCoord;
in vec4 color;
#ifdef FISHEYE_PROJECTION
in vec2 lensCoord;
#endif

void main(void)
{
#ifdef FISHEYE_PROJECTION
    if (dot(lensCoord, lensCoord) > 1.0)
        discard;
#endif
#ifdef CALIBRATED_LIGHTING
    vec2 p = texCoord * kingProfile.x;
    float profile = max(inversesqrt(1.0 + dot(p, p)) - kingProfile.y, 0.0);
    vec3 light = color.rgb * (kingProfile.z * profile * profile);
    writeCalibratedLight(light, cameraExposure);
#else
    fragColor = vec4(color.rgb, color.a * texture(tidalTex, texCoord).r);
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
#endif
}
