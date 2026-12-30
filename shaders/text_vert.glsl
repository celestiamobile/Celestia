layout(location = 0) in vec2 in_VertexPos;
layout(location = 8) in vec4 in_Color;

uniform vec4 glyphs[48];
uniform bool useGlyphColor;

out vec2 texCoord;
out vec4 color;

void main(void)
{
    int index = 3 * gl_InstanceID;
    vec4 rect = glyphs[index];
    vec4 uv = glyphs[index + 1];
    gl_Position = MVPMatrix * vec4(rect.xy + rect.zw * in_VertexPos, 0.0, 1.0);
    texCoord = uv.xy + uv.zw * vec2(in_VertexPos.x, 1.0 - in_VertexPos.y);
    color = useGlyphColor ? glyphs[index + 2] : in_Color;
}
