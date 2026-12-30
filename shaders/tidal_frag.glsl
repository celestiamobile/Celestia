uniform sampler2D tidalTex;

in vec2 texCoord;
in vec4 color;

void main(void)
{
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
