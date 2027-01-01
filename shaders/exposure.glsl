#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
#else
#ifdef SCENE_LINE
    fragColor.rgb *= cameraExposure;
#endif
    meterColor = vec4(0.0);
#endif
