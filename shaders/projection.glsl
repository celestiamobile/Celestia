#ifndef STAR_MATRICES
uniform mat4 ModelViewMatrix;
uniform mat4 ProjectionMatrix;
uniform mat4 MVPMatrix;
#endif

invariant gl_Position;

#ifdef FISHEYE_PROJECTION
vec4 calc_vp(vec4 in_Position)
{
    float PID2 = 1.570796326794896619231322;
    vec4 inPos = ModelViewMatrix * in_Position;
    float l = length(inPos.xy);
    if (l != 0.0)
    {
        float phi = atan(l, -inPos.z);
        float lensR = phi / PID2;
        inPos.xy *= (lensR / l);
    }
    return ProjectionMatrix * inPos;
}
#else
vec4 calc_vp(vec4 in_Position)
{
    return MVPMatrix * in_Position;
}
#endif

void set_vp(vec4 in_Position)
{
    gl_Position = calc_vp(in_Position);
}

void set_point_vp(vec4 in_Position)
{
    set_vp(in_Position);
#ifdef FISHEYE_PROJECTION
    // Fisheye's orthographic projection keeps w positive behind the eye.
    if ((ModelViewMatrix * in_Position).z >= 0.0)
    {
        gl_Position.z = -2.0 * gl_Position.w;
        return;
    }
#endif
    // CPU-assigned depth partitions already contain these sprite anchors.
    // Projection round-off in wide intervals must not clip the whole sprite.
    if (gl_Position.w > 0.0)
        gl_Position.z = clamp(gl_Position.z, -gl_Position.w, gl_Position.w);
}
