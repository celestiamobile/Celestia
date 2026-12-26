layout(location = 0) in vec4 in_Position;

uniform float radius;
uniform float width;
uniform float h;

void main(void)
{
    const float halfPi = 1.5707963267948966;
    float angle = 0.5 * halfPi + halfPi * float(gl_InstanceID);
    float c = cos(angle);
    float s = sin(angle);
    mat3 rot = mat3(c, s, 0.0, -s, c, 0.0, 0.0, 0.0, 1.0);

    float x = in_Position.x * width + radius;
    float y = in_Position.y * h;
    vec3 p = rot * vec3(x, y, 0.0);
    gl_Position = MVPMatrix * vec4(p, 1.0);
}
