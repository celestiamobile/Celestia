layout(std140) uniform ExposureParams
{
    float cameraEV, whiteRadiance, maxEV, middleGray;
    float radiancePerNit, compensationEV, pointArea, weightedTotal;
};
