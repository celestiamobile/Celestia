#ifdef POINT_SPRITE
    float ptSize = pointScale * in_PointSize / length(vec3(ModelViewMatrix * in_Position));
    pointFade = min(1.0, ptSize * ptSize);
    gl_PointSize = ptSize;
#elif defined(STATIC_POINT_SIZE)
    pointFade = 1.0;
    gl_PointSize = in_PointSize * pointScale;
#endif
