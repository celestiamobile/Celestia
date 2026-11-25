layout(location = 0) in vec3 in_Position;
layout(location = 2) in vec3 in_TexCoord0; // reuse [3] as colorIndex

uniform sampler2D colorTex;
uniform mat3 viewMat;
uniform float tidalSize;
uniform float brightness;
uniform float pixelWeight;
uniform bool calibratedGlobular;
uniform float coreSize;
uniform float coreRadiance;
uniform vec2 viewportRcp;

out vec2 texCoord;
out vec4 color;

void main(void)
{
    vec3 p = viewMat * in_Position.xyz * tidalSize;
    texCoord = in_TexCoord0.st;
    float colorIndex = in_TexCoord0.p;
    color = vec4(texture(colorTex, vec2(colorIndex, 0.0)).rgb, min(1.0, 2.0 * brightness * pixelWeight));
    if (calibratedGlobular)
    {
        color.rgb /= max(color.g, 1.0e-6);
        color.a = coreRadiance;
        set_vp(vec4(0.0, 0.0, 0.0, 1.0));
        gl_Position.xy += in_Position.xy * coreSize * viewportRcp * gl_Position.w;
        return;
    }
    set_vp(vec4(p, 1.0));
}
