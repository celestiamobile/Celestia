uniform highp sampler2D starburst;
in vec2 glareUV;
in vec3 light;
flat in vec3 ghost;

vec3 sampleIntensity(vec2 uv)
{
    // Decode the fourth-root texture before averaging intensities.
    vec3 profile = textureLod(starburst, uv, 0.0).rgb;
    profile *= profile;
    return profile * profile;
}

void main()
{
    vec2 d = 0.25 * fwidth(glareUV);
    if (ghost.z > 0.0)
    {
        const vec2 lenses[5] = vec2[5](vec2(0.63, 0.095), vec2(0.23, 0.019),
            vec2(-0.34, 0.042), vec2(-0.56, 0.013), vec2(-1.12, 0.126));
        const vec3 coating[5] = vec3[5](vec3(0.85, 0.28, 0.08), vec3(0.55, 1.9, 1.35),
            vec3(0.18, 0.62, 1.1), vec3(2.1, 1.4, 0.35), vec3(0.25, 0.48, 0.32));
        vec3 result = vec3(0.0);
        for (int i = 0; i < 5; ++i)
        {
            vec2 local = (glareUV - ghost.xy * lenses[i].x) / lenses[i].y;
            vec2 p = abs(local);
            if (max(p.x, p.y) > 1.25)
                continue;
            float hexagon = max(p.y, dot(p, vec2(0.8660254, 0.5)));
            bool soft = i == 0 || i == 4;
            float r = mix(hexagon, length(p), soft ? 0.85 : 0.25);
            // Off-axis pupils are clipped by the lens barrel.
            vec2 pupil = local + ghost.xy * (i < 2 ? 0.88 : -0.88);
            float transmission = 1.0 - smoothstep(0.69, 1.08, length(pupil));
            vec3 edge = vec3(r) - vec3(0.76, 0.80, 0.84);
            vec3 rim = exp(-edge * edge * (soft ? 95.0 : 260.0));
            vec3 disc = 1.0 - smoothstep(vec3(-0.15), vec3(0.14), edge);
            result += coating[i] * transmission * (0.44 * disc + 0.56 * rim);
        }
        fragColor = vec4(light * result, 0.0);
        return;
    }
    vec2 e = vec2(d.x, -d.y);
    vec3 total = sampleIntensity(glareUV - d) + sampleIntensity(glareUV + d)
               + sampleIntensity(glareUV - e) + sampleIntensity(glareUV + e);
    fragColor = vec4(light * (0.25 * total), 0.0);
}
