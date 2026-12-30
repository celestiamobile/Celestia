    vec4 in_Position = nodeTransform * nodePosition;
    vec3 in_Normal = nodeNormalMatrix * nodeNormal;
    if (dot(in_Normal, in_Normal) > 0.0)
        in_Normal = normalize(in_Normal);
