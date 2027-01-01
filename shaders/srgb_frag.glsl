in vec2 texCoord;

uniform highp sampler2D scene;

layout(std140) uniform Display
{
    float exposure;
    float bloomStrength;
    highp uint curve;
    highp uint flags;
    float inverseSceneScale;
};

#ifdef BLOOM
uniform highp sampler2D bloom;
#endif

#ifdef MULTISAMPLE_DEPTH
uniform highp sampler2DMS depthTex;
#elif defined(PRESERVE_DEPTH)
uniform highp sampler2D depthTex;
#endif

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

void main(void)
{
#ifdef PRESERVE_DEPTH
#ifdef MULTISAMPLE_DEPTH
    ivec2 size = textureSize(depthTex);
#else
    ivec2 size = textureSize(depthTex, 0);
#endif
    ivec2 coord = clamp(ivec2(texCoord * vec2(size)), ivec2(0), size - ivec2(1));
    // Sample zero for multisample depth, mip level zero for resolved depth.
    gl_FragDepth = texelFetch(depthTex, coord, 0).r;
    if ((flags & 4u) != 0u)
        return;
#endif
    vec4 color = texture(scene, texCoord);
#ifdef BLOOM
    // Keep the blend finite even at strength one when the HDR scene overflows.
    color.rgb = mix(color.rgb, vec3(0.0), isnan(color.rgb));
    color.rgb = clamp(color.rgb, vec3(0.0), vec3(65504.0));
    if (bloomStrength > 0.0)
        color.rgb = mix(color.rgb, texture(bloom, texCoord).rgb, bloomStrength);
#endif
    color.rgb *= inverseSceneScale;
#ifdef TONE_MAP
    {
        vec3 x = exposure * clamp(color.rgb, vec3(0.0), vec3(65504.0));
        x = mix(x, vec3(0.0), isnan(x));
        if (curve == 2u)
        {
            // Narkowicz's ACES filmic fit, evaluated in the scene's linear RGB space.
            color.rgb = clamp((x * (2.51 * x + 0.03))
                            / (x * (2.43 * x + 0.59) + 0.14), vec3(0.0), vec3(1.0));
        }
        else if (curve == 3u)
        {
            color.rgb = x / (vec3(1.0) + x);
        }
        else
        {
            color.rgb = vec3(1.0) - exp(-x);
        }
    }
#endif
    if ((flags & 2u) == 0u)
        color.rgb = linearToSRGB(color.rgb);
    if ((flags & 8u) != 0u)
    {
        // Static interleaved gradient noise, shared by RGB to keep grays neutral.
        vec2 sceneSize = vec2(textureSize(scene, 0));
        vec2 pixel = floor(texCoord * sceneSize);
        pixel.y = sceneSize.y - 1.0 - pixel.y; // Match WebGPU's top-left origin.
        float noise = fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
        color.rgb = clamp(color.rgb + (noise - 0.5) / 256.0, 0.0, 1.0);
    }
    if ((flags & 1u) != 0u)
    {
        // Additive light has no coverage. After display conversion, use the
        // minimum alpha that preserves its RGB when composited over black.
        color.a = max(color.a, max(color.r, max(color.g, color.b)));
    }
    fragColor = color;
    meterColor = vec4(0.0);
}
