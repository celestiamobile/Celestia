layout(std140) uniform Crosshair
{
    highp mat4 MVPMatrix;
    highp vec4 color;
    highp vec4 shape;
    highp vec4 viewOrigin;
};
