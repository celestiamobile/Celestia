// SPDX-License-Identifier: GPL-2.0-or-later

uniform vec4 localShadow; // near-map center, magnification, normalized depth per km

#ifdef LOCAL_MESH_RECEIVER
uniform mat4 ShadowMatrix0;
vec3 shadowDx;
vec3 shadowDy;

float sampleLocalShadow(vec3 shadowPosition, vec2 depthGradient, float bias, float normalLightCosine, int left)
{
    // Limit subpixel slope compensation to 2.5 cm along the normal.
    float slope = abs(depthGradient.x) + abs(depthGradient.y);
    float slopeBias = slope / (256.0 * shadowMapSize);
    bias = max(bias, min(slopeBias, localShadow.w * 0.000025 / max(abs(normalLightCosine), 0.1)));

    // Anchor 2x2 groups to the map so a texel's reference depth doesn't
    // jump as the receiver moves. The 4x4 kernel spans up to three pairs.
    vec2 position = shadowPosition.xy * shadowMapSize;
    vec2 center = floor(position - 0.5) + 0.5;
    vec2 first = 2.0 * floor((center - 1.0) * 0.5) + 0.5;
    vec2 weights[3];
    vec2 taps[3];
    vec2 total = vec2(0.0);
    vec2 last = vec2(shadowMapSize - 0.5);
    for (int i = 0; i < 3; ++i)
    {
        vec2 lower = first + float(2 * i);
        vec2 d = (lower - position) * 0.5;
        vec2 a = max(vec2(0.0), 1.0 - d * d);
        vec2 b = max(vec2(0.0), 1.0 - (d + 0.5) * (d + 0.5));
        weights[i] = a * a + b * b;
        taps[i] = clamp(lower + b * b / max(weights[i], vec2(1.0e-12)), vec2(0.5), last);
        total += weights[i];
    }
    vec2 dimensions = vec2(textureSize(shadowMapTex0, 0));
    float visibility = 0.0;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
        {
            vec2 lower = first + vec2(2 * x, 2 * y);
            vec2 uv = vec2(taps[x].x + float(left), taps[y].y) / dimensions;
            // Use the shallowest receiver depth in the footprint.
            vec2 nearest = clamp(lower + step(depthGradient, vec2(0.0)), vec2(0.5), last);
            float offset = min(0.0, dot(nearest - position, depthGradient)) / shadowMapSize;
            float weight = weights[x].x * weights[y].y / (total.x * total.y);
            visibility += weight * textureLod(shadowMapTex0, vec3(uv, shadowPosition.z - bias + offset), 0.0);
        }
    // A shared reference can miss a close parallel blocker. Check the
    // central four texels at their own plane depths.
    float coverage = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
        {
            vec2 inner = center + vec2(x, y);
            vec2 blend = 1.0 - abs(inner - position);
            inner = clamp(inner, vec2(0.5), last);
            vec2 innerUV = (inner + vec2(float(left), 0.0)) / dimensions;
            float depth = shadowPosition.z + dot(inner - position, depthGradient) / shadowMapSize;
            coverage += blend.x * blend.y * (1.0 - textureLod(shadowMapTex0, vec3(innerUV, depth - bias), 0.0));
        }
    return visibility * (1.0 - smoothstep(0.75, 1.0, coverage));
}

float filterLocalShadow(vec3 position, vec3 dx, vec3 dy, vec2 depthGradient, float bias, float normalLightCosine, int left)
{
    // Spread samples over large pixels, respecting the 11-texel caster margin.
    float x = length(dx.xy);
    float y = length(dy.xy);
    float texels = (max(x, y) + min(x, y) / 3.0) * shadowMapSize;
    int count = texels <= 2.0 ? 1 : 4;
    float scale = 3.0 / max(24.0, texels);
    vec3 a = (3.0 * dx + dy) * scale;
    vec3 b = (dx - 3.0 * dy) * scale;
    float visibility = 0.0;
    for (int i = 0; i < count; ++i)
    {
        vec3 p = count == 1 ? position :
                 i == 0 ? position + a : i == 1 ? position - a :
                 i == 2 ? position + b : position - b;
        visibility += sampleLocalShadow(p, depthGradient, bias, normalLightCosine, left);
    }
    return visibility / float(count);
}
#endif

float calculateShadow(float normalLightCosine)
{
#ifdef LOCAL_MESH_RECEIVER
    vec3 dx = mat3(ShadowMatrix0) * shadowDx;
    vec3 dy = mat3(ShadowMatrix0) * shadowDy;
    float determinant = dx.x * dy.y - dx.y * dy.x;
    vec2 depthGradient = abs(determinant) > 1.0e-20 ?
        vec2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / determinant :
        vec2(0.0);
    vec3 shadowPosition = (ShadowMatrix0 * shadowTexCoord0).xyz;
#else
    vec3 shadowPosition = shadowTexCoord0.xyz + vec3(0.5);
#endif
    if (any(lessThan(shadowPosition, vec3(0.0))) || any(greaterThan(shadowPosition, vec3(1.0))))
        return 1.0;
    // Retain at least 2.5 cm or four depth24 steps of separation.
    float biasKm = max(0.02 * (1.0 - normalLightCosine) / shadowMapSize, 0.000025);
    float bias = max(localShadow.w * biasKm, 4.0 / 16777215.0);
#ifndef LOCAL_MESH_RECEIVER
    // The planet samples only mesh casters. Avoid slope extrapolation at grazing angles.
    vec2 h = vec2(0.5, -0.5) / shadowMapSize;
    float z = shadowPosition.z - bias;
    return 0.25 * (textureLod(shadowMapTex0, vec3(shadowPosition.xy + h.xx, z), 0.0) +
                   textureLod(shadowMapTex0, vec3(shadowPosition.xy + h.xy, z), 0.0) +
                   textureLod(shadowMapTex0, vec3(shadowPosition.xy + h.yx, z), 0.0) +
                   textureLod(shadowMapTex0, vec3(shadowPosition.xy + h.yy, z), 0.0));
#else
    vec2 nearPosition = (shadowPosition.xy - localShadow.xy) * localShadow.z + 0.5;
    vec2 border = min(nearPosition, 1.0 - nearPosition);
    float nearWeight = localShadow.z > 0.0 ?
        smoothstep(0.0, 0.05, min(border.x, border.y) - 11.0 / shadowMapSize) : 0.0;
    vec2 shadow = vec2(0.0);
    if (nearWeight < 1.0)
        shadow.x = filterLocalShadow(shadowPosition, dx, dy, depthGradient, bias, normalLightCosine, 0);
    if (nearWeight > 0.0)
    {
        dx.xy *= localShadow.z;
        dy.xy *= localShadow.z;
        shadow.y = filterLocalShadow(vec3(nearPosition, shadowPosition.z), dx, dy,
                                     depthGradient / localShadow.z, bias, normalLightCosine, int(shadowMapSize));
    }
    return mix(shadow.x, shadow.y, nearWeight);
#endif
}
