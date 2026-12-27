layout(location = 0) in vec4 in_Position;
flat out highp vec4 markerColor;

void main(void)
{
    int index = viewOrigin.z == 0.0 ? gl_InstanceID : 0;
    markerColor = markers[index].color;
    if (viewOrigin.z == 0.0)
    {
        gl_Position = markers[index].MVPMatrix * vec4(in_Position.xy, 0.0, 1.0);
        return;
    }

    const float halfPi = 1.5707963267948966;
    float angle = 0.5 * halfPi + halfPi * float(gl_InstanceID);
    float c = cos(angle);
    float s = sin(angle);
    mat3 rot = mat3(c, s, 0.0, -s, c, 0.0, 0.0, 0.0, 1.0);

    float x = in_Position.x * shape.y + shape.x;
    float y = in_Position.y * shape.z;
    vec3 p = rot * vec3(x, y, 0.0);
    gl_Position = markers[0].MVPMatrix * vec4(p, 1.0);
}
