uniform highp samplerCube sky;
uniform highp samplerCube volumeSky;
uniform float pixelAreaRatio;
uniform float visualGain;
uniform highp sampler2D angles;
uniform vec3 axis;
uniform float shadow;
uniform float backgroundAlpha;
in vec3 ray;

void main()
{
    vec3 dir = normalize(ray);
    float cosine = dot(dir, axis);
    vec3 tangent = dir - axis * cosine;
    float sine = length(tangent);
    float theta = atan(sine, cosine);
    fragColor = vec4(0.0, 0.0, 0.0, 1.0);
    vec3 volume = vec3(0.0);
    if (theta > shadow)
    {
        int last = textureSize(angles, 0).x - 1;
        float x = float(last) * sqrt((theta - shadow) / (3.14159265 - shadow));
        int i = min(int(x), last - 1);
        float beta = mix(texelFetch(angles, ivec2(i, 0), 0).r,
                         texelFetch(angles, ivec2(i + 1, 0), 0).r, x - float(i));
        vec3 source = axis * cos(beta) + tangent * (sin(beta) / max(sine, 1e-7));
        fragColor = texture(sky, source);
        fragColor.a = max(fragColor.a, backgroundAlpha);
        if (pixelAreaRatio > 0.0)
        {
            // Perspective pixel solid angle scales as cos^3 from each
            // projection axis. Lensing preserves surface brightness.
            vec3 a = abs(source);
            float ratio = 1.0 / (length(ray) * max(max(a.x, a.y), a.z));
            volume = texture(volumeSky, source).rgb * (pixelAreaRatio * ratio * ratio * ratio);
        }
    }
    writeMeterColor(vec4(fragColor.rgb + volume / visualGain, fragColor.a));
    fragColor.rgb += volume;
}
