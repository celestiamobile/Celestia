layout(location = 0) in vec4 in_Position;
in float in_Brightness;

uniform float fadeFactor;

out float shade;

void main(void)
{
    shade = in_Brightness * fadeFactor;
    set_vp(in_Position);
}
