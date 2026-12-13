uniform sampler2D starTex;
uniform highp float cameraExposure;
uniform float radianceScale;
in vec4 color;

void main(void)
{
    fragColor = vec4(color.rgb, color.a * texture(starTex, gl_PointCoord.xy).r);
    fragColor.rgb *= radianceScale * cameraExposure;
}
