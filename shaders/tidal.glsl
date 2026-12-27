#define STAR_MATRICES
layout(std140) uniform Tidal
{
    highp mat4 ModelViewMatrix;
    highp mat4 ProjectionMatrix;
    highp mat4 MVPMatrix;
    highp vec4 screenAxes;
    highp vec3 diffuseLight;
    highp float cameraExposure;
    highp vec3 kingProfile;
    highp float brightness;
    highp float pixelWeight;
};
