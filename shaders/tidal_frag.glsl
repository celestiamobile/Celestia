uniform sampler2D tidalTex;
uniform highp float cameraExposure;

in vec2 texCoord;
in vec4 color;

void main(void)
{
    fragColor = vec4(color.rgb, color.a * texture(tidalTex, texCoord).r);
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
}
