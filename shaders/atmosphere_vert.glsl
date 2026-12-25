layout(location = 0) in vec4 in_Position;
// Don't extrapolate past the shell silhouette at MSAA edges.
centroid out vec3 position;

void main()
{
    position = in_Position.xyz;
    set_vp(in_Position);
}
