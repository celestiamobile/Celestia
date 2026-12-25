    ivec2 grid = terrainGrid();
    vec2 stepUV = terrainPatch.z * vec2(0.5, 1.0);
    vec2 uv = terrainPatch.xy + vec2(grid) * stepUV;
    vec3 terrainOffset;
    TerrainPoint vertex = terrainVertex(grid, uv, stepUV, terrainOffset);
    vec4 in_TexCoord0 = vec4(uv, 0.0, 1.0);
    vec4 in_Position = vec4(vertex.position, 1.0);
    vec3 in_Normal = vertex.normal;
    vec3 in_Tangent = vertex.tangent;
#ifdef REGIONAL_SLOPES
    slopeCoverage = 0.0;
    if (regionLoaded.y == 0.0)
    {
        int row = min(int(uv.y * float(baseColumns / 2)), baseColumns / 2 - 1);
        int cell = row * baseColumns + int(fract(uv.x) * float(baseColumns));
        slopeCoverage = float((regionalBase[cell / 32] >> (cell % 32)) & 1);
        if (heightTile.z > 0.0)
        {
            float coverage = slopeCoverage;
            if (hasTerrainParent())
                coverage = mix(coverage, regionOwner(uv, heightParent.xyz, regionalParent),
                               windowWeight(uv, vec2(0.0), heightParent.xyz, heightParentPages, 0.0));
            coverage = mix(coverage, regionOwner(uv, heightTile.xyz, regionalPages),
                           windowWeight(uv, vec2(0.0), heightTile.xyz, heightPages, heightWindowFade));
            float width = sin(terrainPi * clamp(uv.y, 0.0, 1.0)) * heightTile.w;
            slopeCoverage = mix(slopeCoverage, coverage, smoothstep(1.0, 16.0, width));
        }
    }
#endif
#ifdef REGION_SURFACE
    regionUV0 = regionTransform0.xy + uv * regionTransform0.zw;
#endif
#ifdef REGION_NORMAL
    regionUV1 = regionTransform1.xy + uv * regionTransform1.zw;
#endif
#ifdef REGION_ALBEDO
    regionUV2 = regionTransform2.xy + uv * regionTransform2.zw;
#endif
#ifdef TERRAIN_SHADOWS
    // Only odd vertices can move relative to the parent triangle.
    float odd = float((grid.x | grid.y) & 1);
    terrainClearance = vec4(vertex.clearance, vertex.parentClearance, vertex.weight, odd);
#endif
