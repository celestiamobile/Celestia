#ifdef ANIMATED_MESH
layout(location = 0) in vec4 nodePosition;
layout(location = 1) in vec3 nodeNormal;
layout(location = 2) in vec4 in_TexCoord0;
layout(location = 8) in vec4 in_Color;
uniform mat4 nodeTransform;
uniform mat3 nodeNormalMatrix;
#else
layout(location = 0) in vec4 in_Position;
layout(location = 1) in vec3 in_Normal;
layout(location = 2) in vec4 in_TexCoord0;
layout(location = 8) in vec4 in_Color;
#endif

#ifdef POINT_SIZE
layout(location = 7) in float in_PointSize;
uniform float pointScale;
out float pointFade;
#endif
#ifdef LINE_AS_TRIANGLES
layout(location = 10) in vec4 in_PositionNext;
layout(location = 11) in float in_ScaleFactor;
layout(location = 12) in float in_LineSide;
uniform float lineWidthX, lineWidthY;
out float lineU;
#endif
#ifdef GLTF
layout(location = 6) in vec4 in_Tangent;
out vec4 gltfColor;
out vec4 gltfTangent;
layout(location = 3) in vec4 in_BaseMR;
layout(location = 4) in vec4 in_NormalAO;
layout(location = 5) in vec2 in_EmissionUV;
uniform int secondaryUV;
out vec2 gltfUV[5];
#elif defined(NORMAL_TEXTURE)
layout(location = 6) in vec3 in_Tangent;
#endif
