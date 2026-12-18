layout(location = 3) in vec2 corner;
uniform vec4 screenAxes;
#ifdef CALIBRATED_LIGHTING
uniform vec3 diffuseLight;
#else
uniform sampler2D colorTex;
uniform float brightness;
uniform float pixelWeight;
#endif

out vec2 texCoord;
out vec4 color;
#ifdef FISHEYE_PROJECTION
out vec2 lensCoord;
#endif

void main(void)
{
    // Clip the extended profile at the lens rim, not at its center.
    set_vp(vec4(0.0, 0.0, 0.0, 1.0));
    gl_Position.z = clamp(gl_Position.z, -abs(gl_Position.w), abs(gl_Position.w));
    gl_Position.xy += (mat2(screenAxes.xy, screenAxes.zw) * corner) * gl_Position.w;
#ifdef FISHEYE_PROJECTION
    lensCoord = gl_Position.xy / vec2(ProjectionMatrix[0][0], ProjectionMatrix[1][1]);
#endif
#ifdef CALIBRATED_LIGHTING
    texCoord = corner;
    color = vec4(diffuseLight, 1.0);
#else
    texCoord = corner * 0.5 + 0.5;
    color = vec4(texture(colorTex, vec2(0.0)).rgb, min(1.0, 2.0 * brightness * pixelWeight));
#endif
}
