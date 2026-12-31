#ifndef STAR_MATRICES
uniform mat4 ModelViewMatrix;
uniform mat4 ProjectionMatrix;
uniform mat4 MVPMatrix;
#endif

invariant gl_Position;

vec4 calc_vp(vec4 in_Position)
{
    return MVPMatrix * in_Position;
}

void set_vp(vec4 in_Position)
{
    gl_Position = calc_vp(in_Position);
}

void set_point_vp(vec4 in_Position)
{
    set_vp(in_Position);
    // CPU-assigned depth partitions already contain these sprite anchors.
    // Projection round-off in wide intervals must not clip the whole sprite.
    if (gl_Position.w > 0.0)
#ifdef REVERSE_Z
        gl_Position.z = clamp(gl_Position.z, 0.0, gl_Position.w);
#else
        gl_Position.z = clamp(gl_Position.z, -gl_Position.w, gl_Position.w);
#endif
}
