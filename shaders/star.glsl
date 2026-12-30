#define STAR_MATRICES
layout(std140) uniform Star
{
    highp mat4 MVPMatrix;
    highp vec2 viewportRcp;
    highp float pointScale;
    highp float exposure;
    highp float meterScale;
};
