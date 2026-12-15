in vec2 texCoord;
in float intensity;

uniform sampler2D tex;

void main(void)
{
    vec4 color = texture(tex, texCoord);
    fragColor = vec4(color.rgb * intensity, color.a);
    writeMeterColor(fragColor);
}
