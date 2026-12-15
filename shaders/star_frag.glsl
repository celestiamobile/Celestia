uniform sampler2D starTex;
uniform highp float cameraExposure;
in vec4 color;

void main(void)
{
    fragColor = texture(starTex, gl_PointCoord) * color;
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
}
