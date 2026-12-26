#define STAR_MATRICES
layout(std140) uniform PsfStar
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp vec2 viewportRcp;
    highp float pointRadius;
    highp float pointScale;
    highp float psfA;
    highp float psfB;
    highp float psfMinVisRad;
    highp float meterScale;
    highp vec4 options;
};
