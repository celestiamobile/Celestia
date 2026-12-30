uniform vec3 atmosphereRadius;
uniform float solidRadius;
uniform vec3 modelUnitsPerRadius;
uniform mat3 atmosphereScale;
uniform vec3 atmosphereOrigin;
uniform int hasAtmosphereShell;
uniform int atmosphereSegmentCount;
uniform float atmosphereExtinctionThreshold;
uniform vec3 mieCoeff;
uniform float mieH;
uniform float mieK;
uniform vec3 rayleighCoeff;
uniform vec3 extinctionCoeff;
#ifdef SEPARATE_HEIGHTS
uniform vec3 mieExtinction;
uniform float rayleighH;
#endif

#include "optical_depth.glsl"

#ifdef MULTIPLE_SCATTERING
uniform highp sampler2D multipleScatteringTex;
const float diffuseSize = float(SCATTER_LUT_SIZE);

vec2 atmosphereUV(float r, float mu)
{
    float h = (r - atmosphereRadius.z) / (atmosphereRadius.x - atmosphereRadius.z);
    return vec2(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), sqrt(clamp(h, 0.0, 1.0)));
}

vec3 groundIrradiance(float u)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    vec2 pixel = vec2(u * (diffuseSize - 1.0) + 0.5, size.y - 0.5);
    return textureLod(multipleScatteringTex, pixel / size, 0.0).rgb;
}

vec4 diffuseTransfer(vec2 uv)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    vec2 pixel = uv * (diffuseSize - 1.0) + vec2(0.5, size.x + 0.5);
    return textureLod(multipleScatteringTex, pixel / size, 0.0);
}

vec3 lookupSolarTransmission(vec2 uv)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    return textureLod(multipleScatteringTex, (uv * (size.x - 1.0) + 0.5) / size, 0.0).rgb;
}
#endif

#ifdef SOLAR_LUT_ONLY
vec3 transmittanceToSun(float r, float mu)
{
    return lookupSolarTransmission(atmosphereUV(r, mu));
}
#elif defined(MULTIPLE_SCATTERING) || (defined(NEEDS_TRANSMISSION) && !defined(ATMOSPHERE))
vec3 transmittanceToSun(float r, float mu)
{
    float width = 0.5 * (atmosphereRadius.x + atmosphereRadius.z) * min(0.2, sqrt(2.0 / (atmosphereRadius.z * mieH)));
#ifdef MULTIPLE_SCATTERING
    // Use the table only where its datum shadow does not attenuate sunlight.
    float base = atmosphereRadius.z;
    if (r >= base && (solidRadius == base || r * mu + sqrt(max(0.0, r * r - base * base)) >= width))
        return lookupSolarTransmission(atmosphereUV(r, mu));
#endif
    float visibility = solarVisibility(r * r, r * mu, width);
    if (visibility == 0.0)
        return vec3(0.0);
    float topMu = sqrt(max(0.0, atmosphereRadius.y - r * r * (1.0 - mu * mu))) / atmosphereRadius.x;
    COLUMN depth = max(solarColumn(r, mu) - chapmanToSpace(atmosphereRadius.x, topMu), 0.0);
#ifdef SEPARATE_HEIGHTS
    return visibility * exp(-mieExtinction * depth.x - (extinctionCoeff - mieExtinction) * depth.y);
#else
    return visibility * exp(-extinctionCoeff * depth);
#endif
}
#endif
