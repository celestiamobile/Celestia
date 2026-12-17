#pragma once

#include <string_view>

namespace celestia::engine::gltf
{
inline constexpr std::string_view VertexDeclarations = R"glsl(
out vec4 gltfColor;
out vec4 gltfTangent;
layout(location = 3) in vec4 in_BaseMR;
layout(location = 4) in vec4 in_NormalAO;
layout(location = 5) in vec2 in_EmissionUV;
uniform int secondaryUV;
out vec2 gltfUV[5];
)glsl";

inline constexpr std::string_view Vertex = R"glsl(
gltfColor = in_Color;
gltfTangent = in_Tangent;
gltfUV[0] = (secondaryUV & 1) != 0 ? in_BaseMR.xy : in_TexCoord0.xy;
gltfUV[1] = (secondaryUV & 2) != 0 ? in_BaseMR.zw : in_TexCoord0.xy;
gltfUV[2] = (secondaryUV & 4) != 0 ? in_NormalAO.xy : in_TexCoord0.xy;
gltfUV[3] = (secondaryUV & 8) != 0 ? in_NormalAO.zw : in_TexCoord0.xy;
gltfUV[4] = (secondaryUV & 16) != 0 ? in_EmissionUV : in_TexCoord0.xy;
)glsl";

inline constexpr std::string_view FragmentDeclarations = R"glsl(
in vec4 gltfColor;
in vec4 gltfTangent;
in vec2 gltfUV[5];
uniform vec4 baseFactor;
uniform vec4 surfaceFactors;
uniform vec3 emissionFactor;
uniform float alphaCutoff;
uniform int blendAlpha;
uniform int materialMaps;
uniform sampler2D baseMap;
uniform sampler2D mrMap;
uniform sampler2D normalMap;
uniform sampler2D occlusionMap;
uniform sampler2D emissionMap;

vec3 mappedNormal(vec3 n, vec3 pos)
{
    vec3 t = gltfTangent.xyz;
    float handedness = gltfTangent.w;
    if (handedness == 0.0)
    {
        vec2 dx = dFdx(gltfUV[2]), dy = dFdy(gltfUV[2]);
        float det = dx.x * dy.y - dx.y * dy.x;
        t = (dFdx(pos) * dy.y - dFdy(pos) * dx.y) * sign(det);
        // glTF normal-map +Y points opposite increasing image V.
        handedness = gl_FrontFacing ? -sign(det) : sign(det);
    }
    // Derivative products shrink as the camera zooms in. Test the angle, not their magnitude.
    float scale = max(max(abs(t.x), abs(t.y)), abs(t.z));
    if (scale == 0.0)
        return n;
    t /= scale;
    t -= n * dot(n, t);
    if (dot(t, t) < 1e-12)
        return n;
    t = normalize(t);
    vec3 m = texture(normalMap, gltfUV[2]).xyz * 2.0 - 1.0;
    m.xy *= surfaceFactors.z;
    return normalize(mat3(t, cross(n, t) * handedness, n) * m);
}

// GGX with correlated Smith visibility and Schlick Fresnel. Celestia's
// reflected radiance scale already contains the Lambert 1/pi factor.
vec3 gltfBRDF(vec3 n, vec3 v, vec3 l, vec3 base, float metal, float rough)
{
    float nv = max(dot(n, v), 1e-5);
    float nl = max(dot(n, l), 0.0);
    if (nl <= 0.0)
        return vec3(0.0);
    vec3 h = normalize(v + l);
    float nh = clamp(dot(n, h), 0.0, 1.0);
    float vh = clamp(dot(v, h), 0.0, 1.0);
    float a = max(rough * rough, 0.002);
    float a2 = a * a;
    float d = (1.0 - nh * nh) + nh * nh * a2;
    float distribution = a2 / (d * d);
    float visibility = 0.5 / (nl * sqrt(nv * nv * (1.0 - a2) + a2)
                            + nv * sqrt(nl * nl * (1.0 - a2) + a2));
    float grazing = pow(1.0 - vh, 5.0);
    float dielectric = mix(0.04, 1.0, grazing);
    vec3 f = mix(vec3(dielectric), mix(base, vec3(1.0), grazing), metal);
    return (1.0 - dielectric) * (1.0 - metal) * base + f * (distribution * visibility);
}
)glsl";

inline constexpr std::string_view Surface = R"glsl(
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
)glsl";
} // namespace celestia::engine::gltf
