layout(location = 0) in vec3 in_Position;
layout(location = 2) in vec3 in_TexCoord0; // reuse it for starSize, relStarDensity and colorIndex

uniform sampler2D colorTex;
uniform mat3 m;
uniform vec3 offset;
uniform float brightness;
uniform float pixelWeight;
uniform float scale;
uniform bool calibratedGlobular;
uniform float pointSize;
uniform float luminosityPerWeight;
uniform float pointNormalization;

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
    float br = 2.0 * brightness;

    float s = br * starSize * scale;

    // "Morph" the star-sprite sizes at close observer distance such that
    // the overdense globular core is dissolved upon closing in.
    float obsDistanceToStarRatio = length(p + offset) / clipDistance;
    gl_PointSize = s * min(obsDistanceToStarRatio, 1.0);

    color = vec4(texture(colorTex, vec2(colorIndex, 0.0)).rgb, min(1.0, br * (1.0 - pixelWeight * relStarDensity)));
    if (calibratedGlobular)
    {
        float weight = starSize * starSize * (1.0 - pixelWeight * relStarDensity);
        color.rgb /= max(color.g, 1.0e-6);
        color.a = luminosityPerWeight * weight * pointNormalization /
                  max(dot(p + offset, p + offset), 1.0e-16);
        gl_PointSize = pointSize;
    }
    set_vp(vec4(p, 1.0));
}
