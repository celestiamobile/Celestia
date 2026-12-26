#ifdef BILLBOARD
layout(location = 0) in vec2 in_Position;
layout(location = 15) in vec3 in_Center;
layout(location = 2) in vec2 in_TexCoord0;
out vec2 texCoord;
#else
layout(location = 0) in vec3 in_Position;
#endif
layout(location = 8) in vec4 in_Color;
layout(location = 7) in float in_PointSize;
out vec4 color;

void main(void)
{
    color = in_Color;
#ifdef BILLBOARD
    texCoord = vec2(in_TexCoord0.x, 1.0 - in_TexCoord0.y);
    set_vp(vec4(in_Center, 1.0));
    vec2 extent = in_PointSize * viewportRcp;
    gl_Position.xy += in_Position * extent * gl_Position.w;
#else
    gl_PointSize = pointScale > 0.0 ? pointScale : in_PointSize;
    set_vp(vec4(in_Position, 1.0));
#endif
}
