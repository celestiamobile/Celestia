layout(location = 0) in vec3 in_Position;
layout(location = 2) in vec3 in_TexCoord0; // reuse it for starSize, relStarDensity and colorIndex

uniform sampler2D colorTex;
uniform mat3 m;
uniform vec3 offset;
uniform float brightness;
uniform float pixelWeight;
uniform float scale;
#ifdef CALIBRATED_LIGHTING
layout(location = 3) in vec2 corner;
uniform float samples;
uniform vec2 starRadius;
uniform vec3 starLight;
out vec2 starCoord;
#endif

const float clipDistance = 100.0; // observer distance [ly] from globular, where we
                                  // start "morphing" the star-sprite sizes towards
                                  // their physical values

out vec4 color;

void main(void)
{
    float starSize = in_TexCoord0.s;
    float relStarDensity = in_TexCoord0.t;
    float colorIndex = in_TexCoord0.p;

    vec3 p = m * in_Position.xyz;
#ifdef CALIBRATED_LIGHTING
    vec3 tint = texelFetch(colorTex, ivec2(int(round(colorIndex * 255.0)), 0), 0).rgb;
    float distance2 = max(dot(p + offset, p + offset), 1.0e-16);
    float weight = clamp(samples - float(gl_InstanceID), 0.0, 1.0);
    color = vec4(starLight * (tint / tint.g), starSize * starSize * weight / distance2);
    starCoord = corner * 4.0;
#else
    float br = 2.0 * brightness;

    float s = br * starSize * scale;

    // "Morph" the star-sprite sizes at close observer distance such that
    // the overdense globular core is dissolved upon closing in.
    float obsDistanceToStarRatio = length(p + offset) / clipDistance;
    gl_PointSize = s * min(obsDistanceToStarRatio, 1.0);

    color = vec4(texture(colorTex, vec2(colorIndex, 0.0)).rgb, min(1.0, br * (1.0 - pixelWeight * relStarDensity)));
#endif
    set_point_vp(vec4(p, 1.0));
#ifdef CALIBRATED_LIGHTING
    gl_Position.xy += corner * starRadius * gl_Position.w;
#endif
}
