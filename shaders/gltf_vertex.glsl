gltfColor = in_Color;
gltfTangent = in_Tangent;
gltfUV[0] = (secondaryUV & 1) != 0 ? in_BaseMR.xy : in_TexCoord0.xy;
gltfUV[1] = (secondaryUV & 2) != 0 ? in_BaseMR.zw : in_TexCoord0.xy;
gltfUV[2] = (secondaryUV & 4) != 0 ? in_NormalAO.xy : in_TexCoord0.xy;
gltfUV[3] = (secondaryUV & 8) != 0 ? in_NormalAO.zw : in_TexCoord0.xy;
gltfUV[4] = (secondaryUV & 16) != 0 ? in_EmissionUV : in_TexCoord0.xy;
#ifdef ANIMATED_MESH
    vec3 nodeTangent = mat3(nodeTransform) * in_Tangent.xyz;
    gltfTangent = vec4(dot(nodeTangent, nodeTangent) > 0.0 ? normalize(nodeTangent) : vec3(0.0),
                       in_Tangent.w * sign(determinant(nodeNormalMatrix)));
#endif
