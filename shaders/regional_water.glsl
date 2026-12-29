vec2 waveSlope(vec2 cell)
{
    vec3 h = fract(cell.xyx * vec3(0.1031, 0.1030, 0.0973));
    h += dot(h, h.yzx + 33.33);
    return fract((h.xx + h.yz) * h.zy) * 2.0 - 1.0;
}

vec2 swell(vec2 p)
{
    vec2 i = floor(p);
    vec2 t = smoothstep(vec2(0.0), vec2(1.0), fract(p));
    return mix(mix(waveSlope(i), waveSlope(i + vec2(1, 0)), t.x),
               mix(waveSlope(i + vec2(0, 1)), waveSlope(i + vec2(1, 1)), t.x), t.y);
}

vec3 reflectedSky(vec3 origin, vec3 ray)
{
    // Integrate the outgoing ray from the water to the top of the atmosphere.
    float b = dot(origin, ray);
    float distanceToTop = sqrt(max(0.0, b * b + atmosphereRadius.y - dot(origin, origin))) - b;
    vec3 eyePosition = origin;
    vec3 eyeDir = -ray;
    vec3 atmospherePosition = origin + ray * max(distanceToTop, 0.0);
    vec3 nposition = normalize(origin);
    vec3 scatterEx, scatterColor;
#define LIGHT 0
#include "scatter_light.glsl"
#undef LIGHT
    return scatterColor;
}

float waterFresnel(float cosine)
{
    return 0.0204 + 0.9796 * pow(clamp(1.0 - cosine, 0.0, 1.0), 5.0);
}

vec3 waterRadiance(vec3 origin, vec3 N, vec3 V, float footprint, vec3 diffuse, vec3 directSun)
{
    // Keep the ripples fixed to the body and filter out subpixel slopes.
    const float scale = 6378137.0;
    vec2 xy = vec2(dot(origin, vec3(0.8, 0.0, 0.6)), origin.y) * scale;
    float width = footprint * scale;
    vec2 waves = 0.036 * swell(xy * vec2(0.18, 0.32)) * exp(-0.023 * width * width)
               + 0.055 * swell(xy * vec2(0.43, 0.73)) * exp(-0.13 * width * width);
    vec3 east = normalize(cross(abs(N.y) < 0.999 ? vec3(0, 1, 0) : vec3(1, 0, 0), N));
    vec3 m = normalize(N + east * waves.x + cross(N, east) * waves.y);
    float nv = clamp(dot(m, V), 0.0, 1.0);
    vec3 ray = reflect(-V, m);
    ray = normalize(ray + N * max(0.003 - dot(ray, N), 0.0));
    vec3 sky = reflectedSky(origin, ray);
    vec3 body = diffuse * vec3(0.45, 0.58, 0.65);
    vec3 result = mix(body, sky, waterFresnel(nv));

    // GGX sunlight with correlated Smith visibility. directSun already includes
    // the projected area, atmospheric transmission and local shadowing.
    vec3 L = light_direction[0];
    float nl = clamp(dot(m, L), 0.0, 1.0);
    if (nl > 0.0 && nv > 0.0)
    {
        vec3 H = normalize(V + L);
        float nh = clamp(dot(m, H), 0.0, 1.0);
        const float a2 = 0.007;
        float d = 1.0 - nh * nh * (1.0 - a2);
        float visibility = 0.5 / max(0.001, nl * sqrt(a2 + (1.0 - a2) * nv * nv)
                                         + nv * sqrt(a2 + (1.0 - a2) * nl * nl));
        result += directSun * (waterFresnel(dot(V, H)) * visibility * a2 / (d * d));
    }
    return result;
}
