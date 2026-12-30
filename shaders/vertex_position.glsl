#ifdef TERRAIN
    // Subtract the eye before projection to retain depth precision at cliffs.
    set_vp(vec4(terrainOffset, 1.0));
#elif defined(LINE_AS_TRIANGLES)
    vec4 thisPos = calc_vp(in_Position);
    vec4 nextPos = calc_vp(in_PositionNext);
    thisPos.xy /= thisPos.w;
    nextPos.xy /= nextPos.w;
    vec2 transform = normalize(nextPos.xy - thisPos.xy);
    transform = vec2(transform.y * lineWidthX, -transform.x * lineWidthY) * in_ScaleFactor;
    gl_Position = vec4((thisPos.xy + transform) * thisPos.w, thisPos.zw);
    lineU = in_LineSide;
#else
    set_vp(in_Position);
#endif
