vec4 base = baseFactor * gltfColor;
if ((materialMaps & 1) != 0)
    base *= texture(baseMap, gltfUV[0]);
vec2 mr = surfaceFactors.xy;
if ((materialMaps & 2) != 0)
    mr *= texture(mrMap, gltfUV[1]).bg;
if ((materialMaps & 4) != 0)
    N = mappedNormal(N, position);
if (!gl_FrontFacing)
    N = -N;
float ao = 1.0;
if ((materialMaps & 8) != 0)
    ao = mix(1.0, texture(occlusionMap, gltfUV[3]).r, surfaceFactors.w);
vec3 emission = emissionFactor;
if ((materialMaps & 16) != 0)
    emission *= texture(emissionMap, gltfUV[4]).rgb;
if (base.a < alphaCutoff || (blendAlpha != 0 && base.a == 0.0))
    discard;
vec3 indirectColor = base.rgb * ((1.0 - mr.x) * ao);
diff = vec4(ambientColor * indirectColor + emission, blendAlpha != 0 ? base.a : 1.0);
