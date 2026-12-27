#define STAR_MATRICES
layout(std140) uniform Globular
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp mat3 m;
    highp vec3 offset;
    highp float cameraExposure;
    highp vec3 starLight;
    highp float samples;
    highp vec2 starRadius;
    highp float brightness;
    highp float pixelWeight;
    highp float scale;
};
