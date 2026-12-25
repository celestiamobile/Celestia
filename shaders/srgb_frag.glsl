in vec2 texCoord;

uniform highp sampler2D tex;

#ifdef BLOOM
uniform highp sampler2D bloomTex;
uniform float bloomStrength;
#endif

#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
#elif defined(PRESERVE_DEPTH)
uniform highp sampler2D depthTex;
#endif

#ifdef TONE_MAP
// Exposure for tone mapping.
uniform float exposure;
#endif

#ifdef CONVERT_TO_SRGB
// Apply the sRGB electro-optical transfer function (IEC 61966-2-1).
// Input is assumed to be linear light; output is gamma-encoded for display.
vec3 linearToSRGB(vec3 c)
{
    // Clip to the display range before mix(): half-float HDR overflow can
    // produce infinity, for which mixing the transfer branches yields NaN.
    c = clamp(c, vec3(0.0), vec3(1.0));
    vec3 higher = vec3(1.055) * pow(c, vec3(1.0 / 2.4)) - vec3(0.055);
    vec3 lower  = vec3(12.92) * c;
    // step(edge, x): 0 when x < edge, 1 when x >= edge
    return mix(lower, higher, step(vec3(0.0031308), c));
}
#endif

void main(void)
{
    vec4 color = texture(tex, texCoord);
#ifdef BLOOM
    // Keep the blend finite even at strength one when the HDR scene overflows.
    color.rgb = mix(color.rgb, vec3(0.0), isnan(color.rgb));
    color.rgb = clamp(color.rgb, vec3(0.0), vec3(65504.0));
    if (bloomStrength > 0.0)
        color.rgb = mix(color.rgb, texture(bloomTex, texCoord).rgb, bloomStrength);
#endif
#ifdef TONE_MAP
    vec3 x = exposure * clamp(color.rgb, vec3(0.0), vec3(65504.0));
    x = mix(x, vec3(0.0), isnan(x));
#if defined(TONE_MAP_ACES)
    // Narkowicz's ACES filmic fit, evaluated in the scene's linear RGB space.
    color.rgb = clamp((x * (2.51 * x + 0.03))
                    / (x * (2.43 * x + 0.59) + 0.14), vec3(0.0), vec3(1.0));
#elif defined(TONE_MAP_REINHARD)
    color.rgb = x / (vec3(1.0) + x);
#else
    color.rgb = vec3(1.0) - exp(-x);
#endif
#endif
#ifdef CONVERT_TO_SRGB
    color.rgb = linearToSRGB(color.rgb);
#endif
#ifdef TRANSPARENT_BACKGROUND
    // Additive light has no coverage. After display conversion, use the
    // minimum alpha that preserves its RGB when composited over black.
    color.a = max(color.a, max(color.r, max(color.g, color.b)));
#endif
    fragColor = color;
    meterColor = vec4(0.0);
#ifdef PRESERVE_DEPTH
#ifdef MULTISAMPLE_DEPTH
    ivec2 size = textureSize(depthTex);
#else
    ivec2 size = textureSize(depthTex, 0);
#endif
    ivec2 coord = clamp(ivec2(texCoord * vec2(size)), ivec2(0), size - ivec2(1));
    // Sample zero for multisample depth, mip level zero for resolved depth.
    gl_FragDepth = texelFetch(depthTex, coord, 0).r;
#endif
}
