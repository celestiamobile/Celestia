in vec4 color;
in vec2 texCoord;

uniform sampler2D galaxyTex;
uniform highp float cameraExposure;
uniform float calibratedSamples;

void main(void)
{
    if (calibratedSamples > 0.0)
    {
        // A unit cone integrates to pi / 3 over the sprite disk.
        float mask = max(0.0, 1.0 - length(2.0 * texCoord - 1.0));
        vec3 light = color.rgb * (mask * (3.0 / 3.14159265) * cameraExposure);
        fragColor = vec4(min(light, vec3(65504.0)), 0.0);
        meterColor = vec4(min(light * physicalLightScale, vec3(65504.0)), 0.0);
        return;
    }
    fragColor = vec4(color.rgb, color.a * texture(galaxyTex, texCoord).r);
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
}
