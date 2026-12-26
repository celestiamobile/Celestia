#define STAR_MATRICES
layout(std140) uniform Star
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp vec2 viewportRcp;
    highp float pointScale;
    highp float fisheye;
    highp float exposure;
    highp float meterScale;
    highp float distant;
    highp float padding;
};
