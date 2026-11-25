uniform sampler2D starTex;
uniform bool calibratedGlobular;
uniform float pointSize;
uniform int profileLevel;
in vec4 color;

void main(void)
{
    if (calibratedGlobular)
    {
        float profile = globularProfilePixel(starTex, gl_PointCoord.xy, pointSize, profileLevel);
        vec3 radiance = color.rgb * (color.a * profile);
        float exposure = 1.0;
#ifdef CAMERA_EXPOSURE
        exposure = cameraExposure;
#endif
        fragColor = vec4(min(radiance * exposure, vec3(65504.0)), 1.0);
        meterColor = vec4(min(radiance * (exposure * physicalLightScale), vec3(65504.0)), 1.0);
        return;
    }
    fragColor = vec4(color.rgb, color.a * texture(starTex, gl_PointCoord.xy).r);
#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
#endif
    meterColor = fragColor;
    meterColor.rgb *= physicalLightScale;
}
