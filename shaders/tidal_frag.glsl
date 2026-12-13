uniform sampler2D tidalTex;
uniform highp float cameraExposure;
uniform float radianceScale;

in vec2 texCoord;
in vec4 color;

void main(void)
{
    fragColor = vec4(color.rgb, color.a * texture(tidalTex, texCoord).r);
    fragColor.rgb *= radianceScale * cameraExposure;
}
