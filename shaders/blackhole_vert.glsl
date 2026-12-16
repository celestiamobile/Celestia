uniform mat3 rays;
out vec3 ray;

void main()
{
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    ray = rays * vec3(p, -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
