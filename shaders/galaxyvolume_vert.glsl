layout(location = 0) in vec2 in_Position;
layout(location = 1) in vec4 in_PointRect;
layout(location = 2) in vec2 in_PointCenter;
layout(location = 3) in vec3 in_PointFlux;
uniform vec4  screenRect;
uniform bool  pointBatch;
flat out vec2 batchCenter;
flat out vec3 batchFlux;

void
main(void)
{
    vec4 rect   = pointBatch ? in_PointRect : screenRect;
    gl_Position = vec4(mix(rect.xy, rect.zw, in_Position * 0.5 + 0.5), 0.0, 1.0);
    batchCenter = in_PointCenter;
    batchFlux   = in_PointFlux;
}
