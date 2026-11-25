uniform sampler2D tidalTex;
uniform bool calibratedGlobular;
uniform float profileLOD;
uniform float coreSize;

in vec2 texCoord;
in vec4 color;

void main(void)
{
    if (calibratedGlobular)
    {
        int level = int(floor(profileLOD));
        float profile = globularProfilePixel(tidalTex, texCoord, coreSize, level);
        if (fract(profileLOD) > 0.0)
            profile = mix(profile, globularProfilePixel(tidalTex, texCoord, coreSize, level + 1),
                          fract(profileLOD));
        vec3 radiance = color.rgb * (color.a * profile);
        float exposure = 1.0;
#ifdef CAMERA_EXPOSURE
        exposure = cameraExposure;
#endif
        fragColor = vec4(min(radiance * exposure, vec3(65504.0)), 1.0);
        meterColor = vec4(min(radiance * (exposure * physicalLightScale), vec3(65504.0)), 1.0);
        return;
    }
    fragColor = vec4(color.rgb, color.a * texture(tidalTex, texCoord).r);
#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
#endif
    meterColor = fragColor;
    meterColor.rgb *= physicalLightScale;
}
