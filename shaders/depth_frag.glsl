in vec3 uvAlpha;
uniform vec3 maskParams;
uniform sampler2D baseMap;

void main(void)
{
    if (maskParams.x > 0.0)
    {
        float alpha = uvAlpha.z * maskParams.y;
        if (maskParams.z > 0.0)
            alpha *= texture(baseMap, uvAlpha.xy).a;
        if (alpha < maskParams.x)
            discard;
    }
}
