#include "lights.glsl"
#include "shadows.glsl"
#include "scattering.glsl"

uniform vec3 eyePosition;
centroid in vec3 position;
#ifdef DUAL_SOURCE
#ifdef EXPLICIT_OUTPUT_INDEX
layout(location = 0, index = 1)
#endif
out vec4 atmosphereTransmission;
#endif

void main()
{
    vec3 nposition = normalize(position);
    vec3 eyeDir = normalize(eyePosition - nposition);
#include "scatter_integral.glsl"
#ifdef TRANSMISSION_ONLY
    fragColor = vec4(scatterEx, 1.0);
    meterColor = fragColor;
#else
    fragColor = vec4(scatterColor, 0.0);
#ifdef DUAL_SOURCE
    atmosphereTransmission = vec4(scatterEx, 1.0);
#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
#endif
#else
#include "exposure.glsl"
#endif
#endif
}
