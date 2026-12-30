layout(location = 0) in vec2 in_Position;

void main(void)
{
    float x = in_Position.x * shape.x;
    float y = in_Position.y * shape.x;
    float s = shape.y;
    float c = shape.z;
    vec3 pos = (x * c - y * s + u.w) * u.xyz + (x * s + y * c + v.w) * v.xyz;
    set_vp(vec4(pos, 1.0));
}
