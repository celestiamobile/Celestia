#include "lights.glsl"
#include "shadows.glsl"

uniform vec3 ambientColor, eyePosition;
uniform float ringHalf, ringAtmosphereRadius;
#ifdef SCREEN_RING
uniform float ringPass, ringRadius, ringWidth;
uniform mat3 ringFromPixel;
#else
in vec3 position;
#if NUM_ECLIPSES > 0
in vec4 shadowDepths;
#endif
#ifdef DIFFUSE_TEXTURE
in vec2 diffTexCoord;
#endif
#endif
#ifdef DIFFUSE_TEXTURE
uniform sampler2D diffTex;
#endif
#ifdef CLIP_FAR_PLANE
uniform vec4 ringFarClipPlane;
#endif

void main()
{
#ifdef SCREEN_RING
    if (ringPass < 0.5)
    {
        fragColor = vec4(0.0);
        return;
    }
    vec3 h = ringFromPixel * vec3(floor(gl_FragCoord.xy) + 0.5, 1.0);
    // A covered sample can be in front of the horizon while its pixel center is not.
    if (h.z <= 0.0)
        h += 0.5 * (sign(ringFromPixel[0].z) * ringFromPixel[0] + sign(ringFromPixel[1].z) * ringFromPixel[1]);
    vec2 xy = h.xy / (h.z != 0.0 ? h.z : 1.0);
    vec3 position = vec3(xy.x, 0.0, xy.y);
#if NUM_ECLIPSES > 0
    vec4 shadowDepths = vec4(0.0);
    for (int i = 0; i < NUM_LIGHTS; ++i)
        shadowDepths[i] = dot(position, light_direction[i]);
#endif
#endif
    // Split around the atmosphere without discarding lanes: texture derivatives
    // must match an unsplit draw. The near shell root must lie in (0, 1).
    bool dropFragment = false;
    if (ringHalf != 0.0)
    {
        vec3 ringDir = position - eyePosition;
        float a = dot(ringDir, ringDir);
        float b = dot(eyePosition, ringDir);
        float c = dot(eyePosition, eyePosition) - ringAtmosphereRadius * ringAtmosphereRadius;
        bool behind = b < 0.0 && a + b > 0.0 && b * b >= a * c;
        dropFragment = (ringHalf > 0.0 && behind) || (ringHalf < 0.0 && !behind);
    }
    vec3 diff = ambientColor;
    vec3 eyeDir = normalize(eyePosition - position);
#ifndef DIFFUSE_TEXTURE
    vec4 color = vec4(1.0);
#elif defined(SCREEN_RING)
    vec4 color = texture(diffTex, vec2((length(xy) - ringRadius) / ringWidth, 0.0));
#else
    vec4 color = texture(diffTex, diffTexCoord.st);
#endif
    float opticalDepth = color.a;
#if NUM_LIGHTS > 0
    for (int i = 0; i < NUM_LIGHTS; ++i)
    {
        float litSide = 1.0 - step(0.0, light_direction[i].y * eyeDir.y);
        float intensity = (dot(light_direction[i], eyeDir) + 1.0) * 0.5;
        intensity = mix(intensity, intensity * (1.0 - opticalDepth), litSide);
#if NUM_ECLIPSES > 0
        if (eclipseCounts[i] > 0)
        {
            // Planet shadows on rings retain their linear falloff.
            int j = eclipseOffsets[i];
            float shadow = 1.0 - clamp((2.0 * length(shadowCenter(j, position) - vec2(0.5)) - 1.0)
                                       * shadowFalloff[j], 0.0, shadowMaxDepth[j]);
            intensity *= min(1.0, shadow + step(0.0, shadowDepths[i]));
        }
#endif
        diff += intensity * light_diffuse[i];
    }
#endif
#ifdef CLIP_FAR_PLANE
    if (dot(ringFarClipPlane, vec4(position, 1.0)) < 0.0)
        discard;
#endif
    fragColor = vec4(color.rgb * diff, dropFragment ? 0.0 : opticalDepth);
#include "exposure.glsl"
}
