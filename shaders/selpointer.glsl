#define STAR_MATRICES
layout(std140) uniform SelectionPointer
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp vec4 color;
    highp vec4 u;
    highp vec4 v;
    highp vec4 shape;
};
