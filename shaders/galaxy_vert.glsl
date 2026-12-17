layout(location = 0) in vec4 in_Position;
layout(location = 2) in vec2 in_TexCoord0;
in float in_Size;
in float in_ColorIndex;
in float in_Brightness;

uniform sampler2D colorTex;

uniform mat4 m;
uniform mat3 viewMat;

uniform float size;
uniform float brightness;
uniform float calibratedSamples;
uniform float maxSpriteRadius;
uniform vec3 logicalPixel; // NDC width and height, angular width

out vec4 color;
out vec2 texCoord;

// Account for the projection stretching the sky near the edge of the screen.
float projectedRadius(float angularRadius)
{
    float radius = angularRadius / logicalPixel.z;
#ifdef FISHEYE_PROJECTION
    float theta = length(gl_Position.xy / logicalPixel.xy) * logicalPixel.z * 1.57079632679;
    radius *= sqrt(theta > 0.0 ? theta / sin(theta) : 1.0) / 1.57079632679;
#else
    vec2 slope = clamp(gl_Position.xy / gl_Position.w, -1.0, 1.0) * logicalPixel.z / logicalPixel.xy;
    radius *= pow(1.0 + dot(slope, slope), 0.75);
#endif
    return radius;
}

void main(void)
{
    bool calibrated = calibratedSamples > 0.0;
    float extent = calibrated ? min(in_Size, maxSpriteRadius) : in_Size;
    float s = size * extent;
    vec4 p = m * in_Position;
    float distance2 = max(dot(p.xyz, p.xyz), s * s);
    float screenFrac = s * inversesqrt(distance2);
    if (screenFrac >= 0.1 || dot(viewMat[2], p.xyz) >= 0.0)
    {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    texCoord = in_TexCoord0;
    set_point_vp(p);
    float radius = projectedRadius(screenFrac);
    vec3 tint = texture(colorTex, vec2(in_ColorIndex, 0.0)).rgb;
    if (calibrated)
    {
        radius = max(2.0, radius);
        float weight = clamp(calibratedSamples - float(gl_InstanceID), 0.0, 1.0);
        weight *= 1.0 - smoothstep(0.05, 0.1, screenFrac);
        weight *= extent * extent / max(1.0, 2.0 * in_Size / maxSpriteRadius);
        float flux = brightness * in_Brightness * weight / distance2;
        // Catalog magnitudes specify V-band light; tint must not change it.
        color = vec4((tint / tint.g) * (flux / (radius * radius)), 1.0);
    }
    else
    {
        float alpha = (0.1 - screenFrac) * in_Brightness * brightness;
        color = vec4(tint, alpha);
    }

#ifdef FISHEYE_PROJECTION
    // Fade over the last sprite radius before the center crosses the horizon.
    float rim = 1.0 / logicalPixel.z - length(gl_Position.xy / logicalPixel.xy);
    float fade = smoothstep(0.0, radius, rim);
    color *= calibrated ? vec4(vec3(fade), 1.0) : vec4(1.0, 1.0, 1.0, fade);
#endif
    gl_Position.xy += (2.0 * texCoord - 1.0) * logicalPixel.xy * radius * gl_Position.w;
}
