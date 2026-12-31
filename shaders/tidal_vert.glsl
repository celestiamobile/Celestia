layout(location = 3) in vec2 corner;
#ifndef CALIBRATED_LIGHTING
uniform sampler2D colorTex;
#endif

out vec2 texCoord;
out vec4 color;

void main(void)
{
    set_vp(vec4(0.0, 0.0, 0.0, 1.0));
#ifdef REVERSE_Z
    gl_Position.z = clamp(gl_Position.z, 0.0, abs(gl_Position.w));
#else
    gl_Position.z = clamp(gl_Position.z, -abs(gl_Position.w), abs(gl_Position.w));
#endif
    gl_Position.xy += (mat2(screenAxes.xy, screenAxes.zw) * corner) * gl_Position.w;
#ifdef CALIBRATED_LIGHTING
    texCoord = corner;
    color = vec4(diffuseLight, 1.0);
#else
    texCoord = corner * 0.5 + 0.5;
    color = vec4(texture(colorTex, vec2(0.0)).rgb, min(1.0, 2.0 * brightness * pixelWeight));
#endif
}
