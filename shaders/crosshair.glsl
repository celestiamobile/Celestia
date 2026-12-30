struct MarkerInstance
{
    highp mat4 MVPMatrix;
    highp vec4 color;
};

layout(std140) uniform Crosshair
{
    highp vec4 shape;
    highp vec4 viewOrigin;
    MarkerInstance markers[16];
};
