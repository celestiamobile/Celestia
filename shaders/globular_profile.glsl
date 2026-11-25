vec2 globularTentIntegral(vec2 x)
{
    vec2 left = clamp(x + 1.0, 0.0, 1.0);
    vec2 right = clamp(1.0 - x, 0.0, 1.0);
    return mix(0.5 * left * left, 1.0 - 0.5 * right * right, greaterThan(x, vec2(0.0)));
}

// Integrate a bilinear profile over a pixel; the selected mip is no finer than pixels.
float globularProfilePixel(sampler2D image, vec2 uv, float pixelSize, int level)
{
    ivec2 size = textureSize(image, level);
    vec2 span = vec2(size) / pixelSize;
    vec2 center = uv * vec2(size) - 0.5;
    vec2 low = center - 0.5 * span;
    vec2 high = center + 0.5 * span;
    ivec2 first = ivec2(floor(low));
    float result = 0.0;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
        {
            ivec2 index = first + ivec2(x, y);
            vec2 weight = (globularTentIntegral(high - vec2(index)) -
                           globularTentIntegral(low - vec2(index))) / span;
            result += texelFetch(image, clamp(index, ivec2(0), size - 1), level).r *
                      weight.x * weight.y;
        }
    return result;
}
