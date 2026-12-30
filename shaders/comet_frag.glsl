uniform vec3 color;
uniform highp float cameraExposure;
in float shade;

void main(void)
{
    fragColor = vec4(color, shade);
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
}
