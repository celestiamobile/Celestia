#define STAR_MATRICES
layout(std140) uniform Galaxy
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp mat4 m;
    highp vec4 viewAxis;
    highp vec3 logicalPixel;
    highp float maxSpriteRadius;
    highp float size;
    highp float brightness;
    highp float calibratedSamples;
    highp float cameraExposure;
};
