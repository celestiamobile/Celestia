layout(location = 0) in vec4 in_Position;
layout(location = 2) in vec2 in_TexCoord0;
layout(location = 3) in vec2 in_BaseUV;
uniform int secondaryUV;
layout(location = 8) in vec4 in_Color;
out vec3 uvAlpha;

void main(void)
{
    gl_Position = MVPMatrix * in_Position;
    uvAlpha = vec3(secondaryUV != 0 ? in_BaseUV : in_TexCoord0, in_Color.a);
}
