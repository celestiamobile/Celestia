#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
#else
    meterColor = vec4(0.0);
#endif
