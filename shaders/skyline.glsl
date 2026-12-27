#define STAR_MATRICES
layout(std140) uniform SkyLine
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp vec4 lineColor;
    highp float lineWidthX;
    highp float lineWidthY;
    highp float lineEdge;
    highp float fisheye;
    highp vec4 annotation;
};
