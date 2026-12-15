uniform sampler2D starTex;
uniform highp float cameraExposure;

in vec2 texCoord;
in vec4 v_color;

void main(void)
{
    fragColor = texture(starTex, texCoord) * v_color;
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
}
