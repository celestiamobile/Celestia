    float authored = regionLoaded.y;
    vec3 regional = vec3(0.0);
    if (authored > 0.0)
    {
        regional.xy = 2.0 * texture(regionTex1, regionUV1).rg - 1.0;
        regional.z = sqrt(max(0.0, 1.0 - dot(regional.xy, regional.xy)));
    }
#ifdef REGIONAL_SLOPES
    float derived = slopeCoverage;
#endif
#ifndef NORMAL_TEXTURE
    vec3 slope = N;
    vec3 east = vec3(nposition.z, 0.0, -nposition.x);
    east = dot(east, east) > 0.0 ? normalize(east) : vec3(0.0, 0.0, -1.0);
    N = N * (1.0 - authored) + mat3(east, cross(east, nposition), nposition) * regional;
    float slopeWeight = 1.0 - authored;
#elif defined(DERIVE_NORMALS)
    vec3 slope = N;
    N = nposition;
    float slopeWeight = derived;
#endif
