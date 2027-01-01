layout(location = 0) out vec4 fragColor;
#ifndef DUAL_SOURCE
layout(location = 1) out vec4 meterColor;
uniform highp float physicalLightScale;

void writeMeterColor(vec4 color)
{
    meterColor = vec4(color.rgb * physicalLightScale, color.a);
}
#ifdef CALIBRATED_LIGHTING
// Some RGBA16F blend units truncate faint contributions. Stochastically
// round to the subnormal spacing before blending, using a stable pixel seed.
vec4 halfLight(vec3 light, float seed)
{
    const float units = 16777216.0; // 2^24
    vec3 value = min(light, vec3(65504.0));
    return vec4(floor(value * units + seed) / units, 0.0);
}

void writeCalibratedLight(vec3 light, float exposure)
{
    float seed = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    fragColor = halfLight(light * exposure, seed);
    meterColor = halfLight(light * (exposure * physicalLightScale), seed);
}
#endif
#endif
#if defined(CAMERA_EXPOSURE) || defined(SCENE_LINE)
uniform highp float cameraExposure;
#endif
