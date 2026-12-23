// shadermanager.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "shadermanager.h"
#include "gltfmaterial.h"
#include "gltfshader.h"
#include "terrainshader.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <optional>
#include <ostream>
#include <sstream>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <boost/container_hash/hash.hpp>

#include <fmt/format.h>
#include <fmt/ostream.h>

#include <celutil/flag.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include "atmosphere.h"
#include "body.h"
#include "eclipse.h"
#include "glsupport.h"
#include "lightenv.h"
#include "multiscattering.h"

using celestia::util::GetLogger;
using namespace std::string_view_literals;
namespace gl = celestia::gl;
namespace util = celestia::util;

#define POINT_FADE 1

namespace
{
constexpr TexUsage TransformableTexturesMask = TexUsage::DiffuseTexture
                                             | TexUsage::SpecularTexture
                                             | TexUsage::NormalTexture
                                             | TexUsage::NightTexture
                                             | TexUsage::EmissiveTexture
                                             | TexUsage::OverlayTexture
                                             | TexUsage::GroundAlbedoTexture;

constexpr const int ShadowSampleKernelWidth = 2;

const std::filesystem::path ShaderDirectory{ "shaders" };

constexpr std::array StaticShaderBaseNames
{
    "comet"sv,
    "crosshair"sv,
    "depth"sv,
    "galaxy"sv,
    "globular"sv,
    "largestar"sv,
    "psfstarglow"sv,
    "psfstarglowlarge"sv,
    "psfstarpoint"sv,
    "srgb"sv,
    "selpointer"sv,
    "star"sv,
    "text"sv,
    "tidal"sv,
    "warpmesh"sv,
    "exposuresample"sv,
    "exposurehistogram"sv,
    "exposurereduce"sv,
    "exposuretarget"sv,
    "bloomdownsample"sv,
    "bloomupsample"sv,
    "galaxyvolume"sv,
    "surfacepsf"sv,
};

static_assert(StaticShaderBaseNames.size() == static_cast<std::size_t>(StaticShader::_Count));

constexpr bool isExposureShader(StaticShader shader)
{
    return shader >= StaticShader::ExposureSample && shader <= StaticShader::ExposureTarget;
}

constexpr bool isBloomShader(StaticShader shader)
{
    return shader == StaticShader::BloomDownsample || shader == StaticShader::BloomUpsample;
}

constexpr unsigned int ShadowBitsPerLight = 8;

enum ShaderVariableType
{
    Shader_Float,
    Shader_Integer,
    Shader_Vector2,
    Shader_Vector3,
    Shader_Vector4,
    Shader_Matrix4,
    Shader_Sampler1D,
    Shader_Sampler2D,
    Shader_Sampler3D,
    Shader_SamplerCube,
    Shader_Sampler1DShadow,
    Shader_Sampler2DShadow,
};

enum ShaderInOut
{
    Shader_In,
    Shader_Out
};

constexpr std::string_view errorVertexShaderSource = R"glsl(
layout(location = 0) in vec4 in_Position;
void main(void)
{
    gl_Position = MVPMatrix * in_Position;
}
)glsl"sv;

constexpr std::string_view errorFragmentShaderSource = R"glsl(
void main(void)
{
   fragColor = vec4(1.0, 0.0, 0.0, 1.0);
}
)glsl"sv;

#ifdef GL_ES
constexpr std::string_view VersionHeader = "#version 300 es\n"sv;
constexpr std::string_view CommonHeader = "precision highp float;\nprecision highp sampler2DShadow;\n"sv;
#else
constexpr std::string_view VersionHeader = "#version 330\n"sv;
constexpr std::string_view CommonHeader = "\n"sv;
#endif
constexpr std::string_view VertexHeader = R"glsl(
uniform mat4 ModelViewMatrix;
uniform mat4 ProjectionMatrix;
uniform mat4 MVPMatrix;

invariant gl_Position;
)glsl"sv;

constexpr std::string_view VPFunctionFishEye = R"glsl(
vec4 calc_vp(vec4 in_Position)
{
    float PID2 = 1.570796326794896619231322;
    vec4 inPos = ModelViewMatrix * in_Position;
    float l = length(inPos.xy);
    if (l != 0.0)
    {
        float phi = atan(l, -inPos.z);
        float lensR = phi / PID2;
        inPos.xy *= (lensR / l);
    }
    return ProjectionMatrix * inPos;
}
void set_vp(vec4 in_Position)
{
    gl_Position = calc_vp(in_Position);
}
)glsl"sv;

constexpr std::string_view VPFunctionUsual = R"glsl(
vec4 calc_vp(vec4 in_Position)
{
    return MVPMatrix * in_Position;
}
void set_vp(vec4 in_Position)
{
    gl_Position = calc_vp(in_Position);
}
)glsl"sv;

constexpr std::string_view
VPFunction(bool enabled)
{
    return enabled ? VPFunctionFishEye : VPFunctionUsual;
}

constexpr std::string_view PointVPFunction = R"glsl(
void set_point_vp(vec4 in_Position)
{
    set_vp(in_Position);
#ifdef FISHEYE_PROJECTION
    // Fisheye's orthographic projection keeps w positive behind the eye.
    if ((ModelViewMatrix * in_Position).z >= 0.0)
    {
        gl_Position.z = -2.0 * gl_Position.w;
        return;
    }
#endif
    // CPU-assigned depth partitions already contain these sprite anchors.
    // Projection round-off in wide intervals must not clip the whole sprite.
    if (gl_Position.w > 0.0)
        gl_Position.z = clamp(gl_Position.z, -gl_Position.w, gl_Position.w);
}
)glsl"sv;

constexpr std::string_view NormalVertexPosition = R"glsl(
    set_vp(in_Position);
)glsl"sv;

constexpr std::string_view LineVertexPosition = R"glsl(
    vec4 thisPos = calc_vp(in_Position);
    vec4 nextPos = calc_vp(in_PositionNext);
    thisPos.xy /= thisPos.w;
    nextPos.xy /= nextPos.w;
    vec2 transform = normalize(nextPos.xy - thisPos.xy);
    transform = vec2(transform.y * lineWidthX, -transform.x * lineWidthY) * in_ScaleFactor;
    gl_Position = vec4((thisPos.xy + transform) * thisPos.w, thisPos.zw);
    lineU = in_LineSide;
)glsl"sv;

std::string_view
VertexPosition(const ShaderProperties& props)
{
    return util::is_set(props.texUsage, TexUsage::LineAsTriangles) ? LineVertexPosition : NormalVertexPosition;
}

constexpr std::string_view FragmentHeader = R"glsl(
layout(location = 0) out vec4 fragColor;
#ifndef DUAL_SOURCE
layout(location = 1) out vec4 meterColor;
uniform highp float physicalLightScale;

void writeMeterColor(vec4 color)
{
    meterColor = vec4(color.rgb * physicalLightScale, color.a);
}
#ifdef CALIBRATED_LIGHTING
// Some RGBA16F blend units truncate faint contributions. Stochastically
// round to the subnormal spacing before blending, using a stable pixel seed.
vec4 halfLight(vec3 light, float seed)
{
    const float units = 16777216.0; // 2^24
    vec3 value = min(light, vec3(65504.0));
    return vec4(floor(value * units + seed) / units, 0.0);
}

void writeCalibratedLight(vec3 light, float exposure)
{
    float seed = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    fragColor = halfLight(light * exposure, seed);
    meterColor = halfLight(light * (exposure * physicalLightScale), seed);
}
#endif
#endif
#ifdef CAMERA_EXPOSURE
uniform highp float cameraExposure;
#endif
)glsl"sv;

constexpr std::string_view CameraExposureDefine = "#define CAMERA_EXPOSURE\n"sv;
constexpr std::string_view CameraExposureOutput = R"glsl(
#ifdef CAMERA_EXPOSURE
    fragColor.rgb *= cameraExposure;
    writeMeterColor(fragColor);
#else
    meterColor = vec4(0.0);
#endif
)glsl"sv;

constexpr std::string_view CommonAttribs = R"glsl(
layout(location = 0) in vec4 in_Position;
layout(location = 1) in vec3 in_Normal;
layout(location = 2) in vec4 in_TexCoord0;
layout(location = 8) in vec4 in_Color;
)glsl"sv;

constexpr std::string_view AnimatedAttribs = R"glsl(
layout(location = 0) in vec4 nodePosition;
layout(location = 1) in vec3 nodeNormal;
layout(location = 2) in vec4 in_TexCoord0;
layout(location = 8) in vec4 in_Color;
uniform mat4 nodeTransform;
uniform mat3 nodeNormalMatrix;
)glsl"sv;

constexpr std::string_view AnimatedVertex = R"glsl(
vec4 in_Position = nodeTransform * nodePosition;
vec3 in_Normal = nodeNormalMatrix * nodeNormal;
if (dot(in_Normal, in_Normal) > 0.0)
    in_Normal = normalize(in_Normal);
)glsl"sv;

std::string
LightProperty(unsigned int i, std::string_view property)
{
    return fmt::format("light_{}[{}]", property, i);
}

std::string
ApplyShadow(bool hasSpecular)
{
    constexpr std::string_view code = R"glsl(
if (cosNormalLightDir > 0.0)
{{
    shadowMapCoeff = calculateShadow(cosNormalLightDir);
    diff.rgb *= shadowMapCoeff;
    {}
}}
)glsl"sv;

    return fmt::format(code, hasSpecular ? "spec.rgb *= shadowMapCoeff;"sv : ""sv);
}

constexpr std::string_view
ShaderTypeString(ShaderVariableType type)
{
    switch (type)
    {
    case Shader_Float:
        return "float";
    case Shader_Integer:
        return "int";
    case Shader_Vector2:
        return "vec2";
    case Shader_Vector3:
        return "vec3";
    case Shader_Vector4:
        return "vec4";
    case Shader_Matrix4:
        return "mat4";
    case Shader_Sampler1D:
        return "sampler1D";
    case Shader_Sampler2D:
        return "sampler2D";
    case Shader_Sampler3D:
        return "sampler3D";
    case Shader_SamplerCube:
        return "samplerCube";
    case Shader_Sampler1DShadow:
        return "sampler1DShadow";
    case Shader_Sampler2DShadow:
        return "sampler2DShadow";
    default:
        return "unknown";
    }
}

std::string
IndexedParameter(std::string_view name, unsigned int index0)
{
    return fmt::format("{}{}", name, index0);
}

std::string
IndexedParameter(std::string_view name, unsigned int index0, unsigned int index1)
{
    return fmt::format("{}{}_{}", name, index0, index1);
}

std::string
DeclareUniform(std::string_view name, ShaderVariableType type)
{
    return fmt::format("uniform {} {};\n", ShaderTypeString(type), name);
}

std::string
DeclareUniformArray(std::string_view name, ShaderVariableType type, unsigned int size)
{
    return fmt::format("uniform {} {}[{}];\n", ShaderTypeString(type), name, size);
}

std::string
DeclareInput(std::string_view name, ShaderVariableType type)
{
    return fmt::format("in {} {};\n", ShaderTypeString(type), name);
}

std::string
DeclareOutput(std::string_view name, ShaderVariableType type)
{
    return fmt::format("out {} {};\n", ShaderTypeString(type), name);
}

std::string
DeclareAttribute(std::string_view name, ShaderVariableType type, int location)
{
    return fmt::format("layout(location = {}) in {} {};\n", location, ShaderTypeString(type), name);
}

std::string
DeclareLocal(std::string_view name, ShaderVariableType type)
{
    return fmt::format("{} {};\n", ShaderTypeString(type), name);
}

std::string
DeclareLocal(std::string_view name, ShaderVariableType type, std::string_view value)
{
    return fmt::format("{} {} = {};\n", ShaderTypeString(type), name, value);
}

std::string
RingShadowTexCoord(unsigned int index)
{
    return fmt::format("ringShadowTexCoord.{}", "xyzw"[index]);
}

std::string
CloudShadowTexCoord(unsigned int index)
{
    return fmt::format("cloudShadowTexCoord{}", index);
}

void
DumpShaderSource(std::ostream& out, std::string_view source)
{
    std::size_t lineNumber = 1;
    while (!source.empty())
    {
        auto pos = source.find('\n');
        auto line = source.substr(0, pos);
        fmt::print(out, "{}: {}\n", lineNumber, line);
        if (pos == std::string_view::npos)
            break;

        source = source.substr(pos + 1);
        ++lineNumber;
    }

    out.flush();
}

void DumpVSSource(std::string_view source)
{
    if (g_shaderLogFile == nullptr)
        return;

    *g_shaderLogFile << "Vertex shader source:\n";
    DumpShaderSource(*g_shaderLogFile, source);
    *g_shaderLogFile << '\n';
}

inline void DumpFSSource(std::string_view source)
{
    if (g_shaderLogFile != nullptr)
    {
        *g_shaderLogFile << "Fragment shader source:\n";
        DumpShaderSource(*g_shaderLogFile, source);
        *g_shaderLogFile << '\n';
    }
}

std::string
TextureTransformUniforms(const ShaderProperties& props)
{
    std::string source;
    if (props.hasTextureCoordTransform())
    {
        using TexUsageUnderlyingType = std::underlying_type_t<TexUsage>;
        int nTextures = std::popcount(static_cast<TexUsageUnderlyingType>(props.texUsage & TransformableTexturesMask));
        // The cloud shadow texture comes after the transformable textures and
        // has its own texture coordinate transform.
        if (util::is_set(props.texUsage, TexUsage::CloudShadowTexture))
            ++nTextures;
        if (nTextures > 0)
        {
            source = DeclareUniformArray("texCoordTransform", Shader_Vector4, static_cast<unsigned int>(nTextures));
        }
    }

    return source;
}

std::string
DeclareLights(const ShaderProperties& props)
{
    std::string source;
    if (props.nLights > 0)
    {
        source += DeclareUniformArray("light_direction", Shader_Vector3, props.nLights);
        source += DeclareUniformArray("light_diffuse", Shader_Vector3, props.nLights);
        if (props.hasSpecular())
        {
            source += DeclareUniformArray("light_specular", Shader_Vector3, props.nLights);
            source += DeclareUniformArray("light_halfVector", Shader_Vector3, props.nLights);
        }

        if (props.lightModel == LightingModel::AtmosphereModel || props.hasScattering())
            source += DeclareUniformArray("light_color", Shader_Vector3, props.nLights);
        if (util::is_set(props.texUsage, TexUsage::NightTexture))
            source += DeclareUniformArray("light_brightness", Shader_Float, props.nLights);
    }

    return source;
}


std::string
SeparateDiffuse(unsigned int i)
{
    // Used for packing multiple diffuse factors into the diffuse color.
    return fmt::format("diffFactors.{}", "xyzw"[i & 3]);
}


std::string
SeparateSpecular(unsigned int i)
{
    // Used for packing multiple specular factors into the specular color.
    return fmt::format("specFactors.{}", "xyzw"[i & 3]);
}


// Used by rings shader
std::string
ShadowDepth(unsigned int i)
{
    return fmt::format("shadowDepths.{}", "xyzw"[i & 3]);
}


std::string
TexCoord2D(unsigned int i, bool transform)
{
    using namespace std::string_literals;
    return transform ? fmt::format("(texCoordTransform[{0}].st + texCoordTransform[{0}].pq * in_TexCoord0.st)", i) : "in_TexCoord0.st"s;
}


// Tangent space light direction
std::string
LightDir_tan(unsigned int i)
{
    return fmt::format("lightDir_tan_{}", i);
}


std::string
TangentSpaceTransform(std::string_view dst, std::string_view src)
{
    return fmt::format("{0}.x = dot(T, {1});\n"
                       "{0}.y = dot(-bitangent, {1});\n"
                       "{0}.z = dot(N, {1});\n",
                       dst, src);
}


constexpr std::string_view
NightTextureBlend()
{
#if 1
    // Output the blend factor for night lights textures
    return "totalLight = clamp(1.0 - totalLight, 0.0, 1.0);\ntotalLight = totalLight * totalLight * totalLight * totalLight;\n"sv;
#else
    // Alternate night light blend function; much sharper falloff near terminator.
    return "totalLight = clamp(10.0 * (0.1 - totalLight), 0.0, 1.0);\n"sv;
#endif
}


bool
usesAtmosphericLighting(const ShaderProperties& props)
{
    return props.multipleScattering || util::is_set(props.texUsage, TexUsage::ScatteringFallback);
}


constexpr auto GroundMaps = TexUsage::GroundAlbedoTexture | TexUsage::RegionAlbedo;

bool
usesIndirectLight(const ShaderProperties& props)
{
    return props.multipleScattering || util::is_set(props.texUsage, GroundMaps);
}


bool
needsNormalizedPosition(const ShaderProperties& props)
{
    return props.isViewDependent() || props.hasScattering() || props.hasEclipseShadows() ||
           util::is_set(props.texUsage, GroundMaps | TexUsage::RegionNormal);
}


bool
usesSolarLutOnly(const ShaderProperties& props)
{
    return props.multipleScattering &&
           !util::is_set(props.texUsage, TexUsage::BelowDatum | TexUsage::MeshScattering);
}


bool
usesDisplacedAtmosphere(const ShaderProperties& props)
{
    return util::is_set(props.texUsage, TexUsage::MeshScattering) ||
           (util::is_set(props.texUsage, TexUsage::Terrain) && usesAtmosphericLighting(props));
}


bool
usesPlanetshine(const ShaderProperties& props)
{
    return util::is_set(props.texUsage, TexUsage::PlanetshineScattering);
}

bool
needsTransmission(const ShaderProperties& props)
{
    return usesAtmosphericLighting(props) ||
           (usesPlanetshine(props) && props.lightModel != LightingModel::AtmosphereModel);
}

std::string
SurfaceLight(unsigned int i, std::string_view property, const ShaderProperties& props)
{
    auto light = LightProperty(i, property);
    if ((i == 0 && usesAtmosphericLighting(props)) || (i == 1 && usesPlanetshine(props)))
        light += i == 0 ? " * solarTransmission" : " * reflectedTransmission";
    return light;
}


std::string
AssignDiffuse(unsigned int lightIndex, const ShaderProperties& props)
{
    if (!props.usesShadows() && !props.hasSpecular())
        return fmt::format("diff.rgb += {} * ", SurfaceLight(lightIndex, "diffuse", props));
    else
        return fmt::format("{} = ", SeparateDiffuse(lightIndex));
}


std::string
LunarLambert()
{
    std::string source;

    source += "phaseAngle = degrees(acos(clamp(cosPhaseAngle, -1.0, 1.0)));\n";

    // Limb-darkening parameter L(alpha) for the Moon from McEwen (1996),
    // Lunar and Planetary Science, volume 27, page 841.
    source += "lunarLimbDarkening = 1.0 + phaseAngle * (-0.019 + phaseAngle * (0.242e-3 - phaseAngle * 1.46e-6));\n";

    // While L(alpha) is intended to be used on its own to weigh the Lambert and
    // Lommel-Seeliger functions which compose the lunar-Lambert model, here it
    // is multiplied by the LunarLambert parameter as a rough way to generalize
    // it to other bodies.
    source += "lunarWeight = lunarLambert * max(lunarLimbDarkening, 0.0);\n";

    return source;
}


// Values used in generated shaders:
//    N - surface normal
//    V - view vector: the normalized direction from vertex to eye
//    L - light direction: normalized direction from vertex to light
//    H - half vector for Blinn-Phong lighting: normalized, bisects L and V
//    R - reflected light direction
//    NL - dot product of light and normal vectors
//    NV - dot product of light and view vectors
//    NH - dot product of light and half vectors

std::string
AddDirectionalLightContrib(unsigned int i, const ShaderProperties& props)
{
    std::string source;

    const bool groundBounce = util::is_set(props.texUsage, GroundMaps);
    const bool reflected = i == 1 && usesPlanetshine(props);
    const bool atmospheric = (i == 0 && usesAtmosphericLighting(props)) || reflected;
    const bool indirect = usesIndirectLight(props) && props.effects != LightingEffects::CloudLighting;
    if (reflected)
    {
        // Reuse the solar calculations in a local scope. Only the primary
        // sky contribution should be modulated by the Sun's shadows.
        source += "vec3 reflectedTransmission;\n";
        if (indirect)
            source += "vec3 reflectedSky;\n";
        source += "{\n";
    }
    if (atmospheric || (i == 0 && groundBounce))
        source += "float solarMu = dot(nposition, " + LightProperty(i, "direction") + ");\n";

    if (atmospheric)
    {
        source += usesDisplacedAtmosphere(props)
            ? "float solarRadius = length(atmospherePosition);\n"
            : "float solarRadius = 1.0;\n";
        if (props.effects == LightingEffects::CloudLighting || usesDisplacedAtmosphere(props))
        {
            // Preserve the solar ray's impact parameter for surfaces above the shell.
            source += R"glsl(
vec3 solarTransmission = vec3(1.0);
float projection = solarRadius * solarMu;
float entrySq = projection * projection - (solarRadius * solarRadius - atmosphereRadius.y);
if (solarRadius <= atmosphereRadius.x || (solarMu < 0.0 && entrySq > 0.0))
{
    float entryRadius = min(solarRadius, atmosphereRadius.x);
    float entryMu = solarRadius <= atmosphereRadius.x ? solarMu : -sqrt(max(0.0, entrySq)) / atmosphereRadius.x;
    solarTransmission = transmittanceToSun(entryRadius, entryMu);
}
)glsl";
        }
        else
            source += "vec3 solarTransmission = transmittanceToSun(solarRadius, solarMu);\n";
    }

    if (reflected)
        source += "reflectedTransmission = solarTransmission;\n";

    if ((i == 0 || reflected) && indirect)
    {
        if (props.multipleScattering)
            source += "vec3 skyLight = " + LightProperty(i, "diffuse") +
                      " * groundIrradiance(atmosphereUV(solarRadius, solarMu).x);\n";
        else
            source += "vec3 skyLight = vec3(0.0);\n";

        if (groundBounce)
        {
            // Project isotropic sky and Lambertian ground onto the slope before local self-shadowing.
            source += "vec3 groundLight = skyLight + max(solarMu, 0.0) * " + SurfaceLight(i, "diffuse", props) + ";\n";
            if (util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture))
                source += "vec4 groundAlbedo = texture(groundAlbedoTex, groundTexCoord.xy) * groundTexCoord.z;\n";
            else
                source += "vec4 groundAlbedo = vec4(0.0);\n";
            if (util::is_set(props.texUsage, TexUsage::RegionAlbedo))
                source += "if (regionLoaded.z > 0.0 && regionLoaded.y == 0.0) {\n"
                          "    vec4 bounce = texture(regionTex2, regionUV2);\n"
                          "    groundAlbedo = bounce + (1.0 - bounce.a) * groundAlbedo;\n"
                          "}\n";
            if (util::is_set(props.texUsage, TexUsage::RegionNormal))
                source += "groundAlbedo *= slopeWeight;\n";
            source += util::is_set(props.texUsage, TexUsage::RegionNormal) ? "vec3 ground = slope;\n" : "vec3 ground = N;\n";
            source += "float groundView = 0.5 * (1.0 - clamp(dot(ground, nposition), -1.0, 1.0));\n"
                      "skyLight += groundView * (groundLight * groundAlbedo.rgb - skyLight * groundAlbedo.a);\n";
        }
    }

    if (reflected)
    {
        if (indirect)
            source += "reflectedSky = skyLight;\n";
        source += "}\n";
    }

    std::string lunarFacing;
    if (props.lightModel == LightingModel::ParticleDiffuseModel)
    {
        // The ParticleDiffuse model doesn't use a surface normal; vertices
        // are lit as if they were infinitesimal spherical particles,
        // unaffected by light direction except when considering shadows.
        source += "NL = 1.0;\n";
    }
    else if (props.effects == LightingEffects::CloudLighting)
    {
        // GPU Gems, Chapter 16.2, "Simple Scattering Approximations":
        // https://developer.nvidia.com/gpugems/gpugems/part-iii-materials/chapter-16-real-time-approximations-subsurface-scattering
        std::string sunCos = IndexedParameter("cloudSunCos", i);
        std::string twilight = IndexedParameter("cloudTwilight", i);
        source += "float " + sunCos + " = dot(N, " + LightProperty(i, "direction") + ");\n";
        source += "float " + twilight + " = max(0.0, (" + sunCos
                  + " + cloudHorizon) / (1.0 + cloudHorizon));\n";
        source += "NL = " + twilight + ";\n";
    }
    else
    {
        source += "NL = max(0.0, dot(N, " + LightProperty(i, "direction") + "));\n";
        if (util::is_set(props.texUsage, TexUsage::RegionNormal) && !props.usesTangentSpaceLighting())
        {
            auto facing = "mix(1.0, clamp(dot(nposition, " + LightProperty(i, "direction") + ") * 8.0, 0.0, 1.0), authored)";
            if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
                lunarFacing = " * " + facing;
            else
                source += "NL *= " + facing + ";\n";
        }
    }

    if (props.usesTangentSpaceLighting())
    {
        source += TangentSpaceTransform(LightDir_tan(i), LightProperty(i, "direction"));
    }
    else if (props.hasSpecular())
    {
        if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
        {
            source += "cosPhaseAngle = dot(eyeDir, " + LightProperty(i, "direction") + ");\n";
            source += LunarLambert();
            source += AssignDiffuse(i, props) + " mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), lunarWeight)" + lunarFacing + ";\n";
        }
        else
        {
            source += SeparateDiffuse(i) + " = NL;\n";
        }
    }
#if 0
    else if (props.lightModel == LightingModel::OrenNayarModel)
    {
        source += "float cosAlpha = min(NV, NL);\n";
        source += "float cosBeta = max(NV, NL);\n";
        source += "float sinAlpha = sqrt(1.0 - cosAlpha * cosAlpha);\n";
        source += "float sinBeta = sqrt(1.0 - cosBeta * cosBeta);\n";
        source += "float tanBeta = sinBeta / cosBeta;\n";
        source += "float cosAzimuth = dot(normalize(eye - in_Normal * NV), normalize(light - in_Normal * NL));\n";
        // TODO: precalculate these constants; place them in uniform values
        source += "float roughness2 = 0.7 * 0.7;\n";
        source += "float A = 1.0f - (0.5f * roughness2) / (roughness2 + 0.33);\n";
        source += "float B = (0.45f * roughness2) / (roughness2 + 0.09);\n";
        // TODO: add normalization factor so that max brightness is always 1
        // TODO: add gamma correction
        source += "float d = NL * (A + B * sinAlpha * tanBeta * max(0.0, cosAzimuth));\n";
        if (props.usesShadows())
        {
            source += SeparateDiffuse(i) += " = d;\n";
        }
        else
        {
            source += "diff.rgb += " + LightProperty(i, "diffuse") + " * d;\n";
        }
    }
#endif
    else if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
    {
        source += "cosPhaseAngle = dot(eyeDir, " + LightProperty(i, "direction") + ");\n";
        source += LunarLambert();
        source += AssignDiffuse(i, props) + " mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), lunarWeight)" + lunarFacing + ";\n";
    }
    else if (props.usesShadows() || props.lightModel == LightingModel::GltfModel)
    {
        // When there are shadows, we need to track the diffuse contributions
        // separately for each light.
        source += SeparateDiffuse(i) + " = NL;\n";
        if (props.hasSpecular())
            source += SeparateSpecular(i) + " = pow(NH, shininess);\n";
    }
    else
    {
        source += "diff.rgb += " + SurfaceLight(i, "diffuse", props) + " * NL;\n";
        if (props.hasSpecular())
            source += "spec.rgb += " + SurfaceLight(i, "specular", props) + " * (pow(NH, shininess) * NL);\n";
    }

    if (util::is_set(props.texUsage, TexUsage::NightTexture) && !props.usesTangentSpaceLighting())
        source += "totalLight += NL" + lunarFacing + " * " + LightProperty(i, "brightness") + ";\n";

    return source;
}


constexpr std::string_view TerrainSelfShadow = R"glsl(
{
    // Interpolate the two horizons independently, then fade their visibility.
    float weight = clamp(terrainClearance.z / max(terrainClearance.w, 1.0e-6), 0.0, 1.0);
    vec2 visibility = smoothstep(-terrainPenumbra, terrainPenumbra, terrainClearance.xy);
    shadow *= mix(visibility.x, visibility.y, weight);
}
)glsl"sv;

std::string
TerrainSelfShadowCode(const ShaderProperties &props)
{
    if (!props.hasLocalShadowMap())
        return std::string(TerrainSelfShadow);
    std::string source = R"glsl(
{
    // Interpolate the two horizons independently, then fade their visibility.
    float weight = clamp(terrainClearance.z / max(terrainClearance.w, 1.0e-6), 0.0, 1.0);
    vec2 visibility = smoothstep(-terrainPenumbra, terrainPenumbra, terrainClearance.xy);
    float terrainVisibility = mix(visibility.x, visibility.y, weight);
)glsl";
    source += "shadow *= min(terrainVisibility, calculateShadow(cosNormalLightDir));\n";
    return source + "}\n";
}

std::string
BeginLightSourceShadows(const ShaderProperties& props, unsigned int light)
{
    std::string source;

    if (props.usesTangentSpaceLighting() ||
        (usesIndirectLight(props) && light == 0 && props.hasShadowsForLight(light)))
    {
        if (props.hasShadowsForLight(light))
            source += "shadow = vec3(1.0);\n";
    }
    else
    {
        source += "shadow = vec3(" + SeparateDiffuse(light) + ");\n";
    }

    if (props.hasSelfShadowForLight(light) && !usesIndirectLight(props))
        source += TerrainSelfShadowCode(props);

    if (props.hasRingShadowForLight(light))
    {
        const std::string ringShadowTexCoord = IndexedParameter("ringShadowTexCoord", light);

        source += DeclareLocal(ringShadowTexCoord,
                               Shader_Float,
                               RingShadowTexCoord(light));
        source += "if ((dot(position * ringScale, ringPlane.xyz) + ringPlane.w) * dot(" +
                  LightProperty(light, "direction") + ", ringPlane.xyz) <= 0.0 &&\n";
        source += "    " + ringShadowTexCoord + " >= 0.0 && " + ringShadowTexCoord + " <= 1.0)\n{\n";
        source += "shadow *= 1.0 - textureLod(ringTex, vec2(" + ringShadowTexCoord + ", 0.0), " +
                  IndexedParameter("ringShadowLOD", light) + ").a;\n";
        source += "}\n";
    }

    if (props.hasCloudShadowForLight(light))
    {
        source += "shadow *= 1.0 - texture(cloudShadowTex, " + CloudShadowTexCoord(light) + ").a * 0.75;\n";
    }

    return source;
}


std::string
DeclareEclipseShadows(const ShaderProperties& props)
{
    if (!props.hasEclipseShadows())
        return {};

    std::string source = celestia::engine::EclipseShaderFunctions();
    for (unsigned int i = 0; i < props.nLights; ++i)
    {
        for (unsigned int j = 0; j < props.getEclipseShadowCountForLight(i); ++j)
        {
            source += DeclareUniform(IndexedParameter("shadowTexGenS", i, j), Shader_Vector4);
            source += DeclareUniform(IndexedParameter("shadowTexGenT", i, j), Shader_Vector4);
            source += DeclareUniform(IndexedParameter("shadowGeometry", i, j), Shader_Vector4);
            source += DeclareUniform(IndexedParameter("shadowSourceRadius", i, j), Shader_Vector4);
        }
    }
    return source;
}

std::string
ShadowCenter(unsigned int light, unsigned int shadow, std::string_view position)
{
    return fmt::format("vec2(dot(vec4({0}, 1.0), {1}), dot(vec4({0}, 1.0), {2}))",
                       position, IndexedParameter("shadowTexGenS", light, shadow),
                       IndexedParameter("shadowTexGenT", light, shadow));
}

std::string
Shadow(unsigned int light, unsigned int shadow,
       std::string_view position = "position"sv, std::string_view visibility = "shadow"sv)
{
    return fmt::format("{} *= eclipseTransmission({}, {}, dot(vec4({}, 1.0), {}));\n",
                       visibility, ShadowCenter(light, shadow, position),
                       IndexedParameter("shadowGeometry", light, shadow), position,
                       IndexedParameter("shadowSourceRadius", light, shadow));
}


std::string
ShadowsForLightSource(const ShaderProperties& props, unsigned int light)
{
    std::string source = BeginLightSourceShadows(props, light);

    for (unsigned int i = 0; i < props.getEclipseShadowCountForLight(light); i++)
        source += Shadow(light, i);

    // External occluders affect both terms. The surface cosine and terrain
    // horizon affect only the direct beam, not sky or ground bounce.
    if (usesIndirectLight(props) && light == 0 && props.hasShadowsForLight(light))
    {
        if (props.effects != LightingEffects::CloudLighting)
            source += "skyLight *= shadow;\n";
        if (!props.usesTangentSpaceLighting())
            source += "shadow *= " + SeparateDiffuse(light) + ";\n";
    }

    if (props.hasSelfShadowForLight(light) && usesIndirectLight(props))
        source += TerrainSelfShadowCode(props);

    if (props.hasLocalShadowMap() && light == 0 && !props.hasSelfShadowForLight(light))
        source += "shadow *= calculateShadow(gl_FrontFacing ? cosNormalLightDir : "
                  "-cosNormalLightDir);\n";

    return source;
}


std::string
ScatteringPhaseFunctions(const ShaderProperties& /*unused*/)
{
    std::string source;

    // Evaluate the Mie and Rayleigh phase functions; both are functions of the cosine
    // of the angle between the view vector and light vector
    source += "    float phMie = (1.0 - mieK * mieK) / ((1.0 + mieK * cosTheta) * (1.0 + mieK * cosTheta));\n";
    source += "    float phRayleigh = 0.75 * (1.0 + cosTheta * cosTheta);\n";

    return source;
}


std::string
ChapmanOpticalDepth(const ShaderProperties& props)
{
    // Pack Mie (x) and Rayleigh (y) columns to share ray geometry and branches.
    // Rasterized limb rays can dip below the datum even on a smooth ellipsoid.
    const bool extendBelowDatum = needsTransmission(props) &&
                                  (!usesSolarLutOnly(props) || props.lightModel == LightingModel::AtmosphereModel);
    std::string_view columnType = props.separateRayleighMieScaleHeights ? "vec2"sv : "float"sv;
    std::string source = fmt::format(R"glsl({0} {2}(float r, float mu, bool terrainView)
{{
    {0} inverseScaleHeight = {1};
    mu = clamp(mu, -1.0, 1.0);
    {0} X = r * inverseScaleHeight;
    {0} density = exp(min((atmosphereRadius.z - r) * inverseScaleHeight, 0.0));
    {0} grazing = sqrt(1.5707963267948966 * X);
    // Match the tangent slope (-X) for short terrain paths. The ordinary
    // approximation overstates horizontal density when subtracting columns.
    if (terrainView)
    {{
        {0} x = grazing * mu;
        {0} scale = 1.0 + (1.0 - 2.0 / 3.141592653589793) * x;
        return (density / inverseScaleHeight) * grazing * scale / (x * scale + (1.0 - mu * mu));
    }}
    if (mu >= 0.0)
        return (density / inverseScaleHeight) * grazing / ((grazing - 1.0) * mu + 1.0);
    float sinZenith = sqrt(max(1.0e-8, 1.0 - mu * mu));
    {0} tangentDensity = exp(min((atmosphereRadius.z - r * sinZenith) * inverseScaleHeight, 0.0));
    {0} upward = (density / inverseScaleHeight) * grazing / ((grazing - 1.0) * (-mu) + 1.0);
    return max((2.0 * tangentDensity / inverseScaleHeight) * sqrt(1.5707963267948966 * X * sinZenith) - upward, 0.0);
}}
)glsl",
        columnType,
        props.separateRayleighMieScaleHeights ? "vec2(mieH, rayleighH)" : "mieH",
        extendBelowDatum ? "chapmanAboveDatum" : "chapmanToSpace");

    if (extendBelowDatum)
    {
        // Below the reference radius density is constant up to the datum crossing.
        source += fmt::format(R"glsl(
{0} chapmanToSpace(float r, float mu, bool terrainView)
{{
    float base = atmosphereRadius.z;
    if (r >= base)
        return chapmanAboveDatum(r, mu, terrainView);
    float p = r * mu;
    float q = sqrt(p * p + (base - r) * (base + r));
    return (q - p) + chapmanAboveDatum(base, q / base, terrainView);
}}
)glsl", columnType);
    }

    source += fmt::format(R"glsl(
{0} chapmanToSpace(float r, float mu)
{{
    return chapmanToSpace(r, mu, false);
}}
)glsl", columnType);

    if (extendBelowDatum)
    {
        source += fmt::format(R"glsl(
float solarVisibility(float radiusSq, float p, float width)
{{
    float horizon = sqrt(max(0.0, radiusSq - solidRadius * solidRadius));
    return smoothstep(-width, width, p + horizon);
}}

// An inward view ray can cross the datum even when both endpoints are above it.
{0} signedColumn(float r, float mu, bool terrainView)
{{
    if (mu >= 0.0 || r < atmosphereRadius.z)
        return chapmanToSpace(r, mu, terrainView);
    float tangent = r * sqrt(max(0.0, 1.0 - mu * mu));
    return 2.0 * chapmanToSpace(tangent, 0.0, terrainView) - chapmanToSpace(r, -mu, terrainView);
}}

{0} viewColumnToSpace(float r, float mu)
{{
    return signedColumn(r, mu, {1});
}}

{0} solarColumn(float r, float mu)
{{
    return solidRadius < atmosphereRadius.z ? signedColumn(r, mu, false) : chapmanToSpace(r, mu);
}}
)glsl", columnType, util::is_set(props.texUsage, TexUsage::TerrainScattering));
    }

    if (props.multipleScattering)
        return source;

    source += R"glsl(
float chapmanFromAtmosphereBoundary(float mu, float grazing)
{
    return (atmosphereExtinctionThreshold / mieH) * grazing /
           ((grazing - 1.0) * clamp(mu, 0.0, 1.0) + 1.0);
}

float chapmanFromAtmosphereBoundaryWithScaleHeight(float mu, float columnScale, float grazing)
{
    return columnScale / ((grazing - 1.0) * clamp(mu, 0.0, 1.0) + 1.0);
}
)glsl";
    return source;
}

constexpr std::string_view
SeparateAtmosphereScatteringAccumulation()
{
    return R"glsl(
            float rayleighOdSun = max(0.0, sunColumn.y - chapmanFromAtmosphereBoundaryWithScaleHeight(boundaryMu, rayleighBoundaryColumnScale, rayleighBoundaryGrazing));
            odSun = max(0.0, sunColumn.x - chapmanFromAtmosphereBoundaryWithScaleHeight(boundaryMu, mieBoundaryColumnScale, atmosphereBoundaryGrazing));
            vec3 sampleTransmittance = exp(-mieExtinctionCoeff * (odAtm + odSun) - rayleighExtinctionCoeff * (rayleighOdAtm + rayleighOdSun));
            vec3 segmentTau = mieExtinctionCoeff * segmentDepth + rayleighExtinctionCoeff * rayleighSegmentDepth;
            vec3 segmentIntegral = (vec3(1.0) - exp(-segmentTau)) / max(segmentTau, vec3(1.0e-18));
            vec3 thinIntegral = vec3(1.0) - segmentTau * 0.5 + segmentTau * segmentTau * (1.0 / 6.0);
            vec3 thinMask = vec3(1.0) - step(vec3(1.0e-3), segmentTau);
            segmentIntegral = mix(segmentIntegral, thinIntegral, thinMask);
            mieScatteredLight += sampleTransmittance * (segmentDepth * segmentIntegral * sunVisibility);
            rayleighScatteredLight += sampleTransmittance * (rayleighSegmentDepth * segmentIntegral * sunVisibility);
)glsl";
}

constexpr std::string_view
LegacyAtmosphereScatteringAccumulation()
{
    return R"glsl(
            odSun = max(0.0, sunColumn - chapmanFromAtmosphereBoundary(boundaryMu, atmosphereBoundaryGrazing));
            vec3 segmentTau = extinctionCoeff * segmentDepth;
            vec3 segmentIntegral = (vec3(1.0) - exp(-segmentTau)) * invExtinction;
            vec3 thinIntegral = segmentDepth * (vec3(1.0) - segmentTau * 0.5 + segmentTau * segmentTau * (1.0 / 6.0));
            vec3 thinMask = vec3(1.0) - step(vec3(1.0e-3), segmentTau);
            segmentIntegral = mix(segmentIntegral, thinIntegral, thinMask);
            vec3 sampleTransmittance = exp(-extinctionCoeff * (odAtm + odSun));
            scatteredLight += sampleTransmittance * (segmentIntegral * sunVisibility);
)glsl";
}


std::string
AtmosphereShadows(const ShaderProperties& props, unsigned int lightIndex)
{
    std::string source;
    // Mesh shadow transforms expect model units, not the atmosphere's radius units.
    if (util::is_set(props.texUsage, TexUsage::MeshScattering) &&
        (props.getEclipseShadowCountForLight(lightIndex) > 0 || props.hasRingShadowForLight(lightIndex)))
        source += "        atmSamplePointSun *= modelUnitsPerRadius;\n";
    for (unsigned int i = 0; i < props.getEclipseShadowCountForLight(lightIndex); ++i)
        source += Shadow(lightIndex, i, "atmSamplePointSun"sv, "sunVisibility"sv);
    if (lightIndex == 0 && props.hasRingShadowForLight(0))
    {
        source += "        vec3 atmosphereRingShadowPosition = atmSamplePointSun * ringScale;\n";
        source += "        float atmosphereRingPlaneDistance = -(dot(atmosphereRingShadowPosition, ringPlane.xyz) + ringPlane.w);\n";
        source += "        float atmosphereRingShadowDistance = atmosphereRingPlaneDistance / dot("
                  + LightProperty(lightIndex, "direction") + ", ringPlane.xyz);\n";
        source += "        if (atmosphereRingShadowDistance >= 0.0)\n";
        source += "        {\n";
        source += "            vec3 atmosphereRingShadowProjection = atmosphereRingShadowPosition + "
                  + LightProperty(lightIndex, "direction") + " * atmosphereRingShadowDistance;\n";
        source += "            float atmosphereRingShadowTexCoord = (length(atmosphereRingShadowProjection - ringCenter) - ringRadius) * ringWidth;\n";
        source += "            if (atmosphereRingShadowTexCoord >= 0.0 && atmosphereRingShadowTexCoord <= 1.0)\n";
        source += "                sunVisibility *= 1.0 - textureLod(ringTex, vec2(atmosphereRingShadowTexCoord, 0.0), ringShadowLOD0).a;\n";
        source += "        }\n";
    }
    return source;
}


std::string
MultipleScatteringIntegral(const ShaderProperties& props, unsigned int lightIndex)
{
    std::string_view columnType = props.separateRayleighMieScaleHeights ? "vec2"sv : "float"sv;
    // Both halves of a ray share the same tangent. Only the segment
    // crossing it needs the full chord column rather than a difference.
    std::string source = fmt::format(R"glsl(
    const bool terrainView = {1};
    {0} cachedViewColumn = chapmanToSpace(viewStartRadius, abs(viewStartMu), terrainView);
    {0} chord = {0}(0.0);
)glsl", columnType, util::is_set(props.texUsage, TexUsage::TerrainScattering));
    source += props.separateRayleighMieScaleHeights
        ? "    float inverseHeight = min(mieH, rayleighH);\n"
        : "    float inverseHeight = mieH;\n";
    const bool dualSource = props.effects == LightingEffects::AtmosphereDualSource;
    if (dualSource)
        source += "    bool truncated = false;\n    vec3 fullTransmission = vec3(1.0);\n";
    // At the solid limb the ray suddenly extends to the far side of the
    // shell. If the tangent is already opaque, keep sampling the near side
    // as on the neighboring surface ray instead of doubling the step size.
    source += R"glsl(
    float shell = atmosphereRadius.x - atmosphereRadius.z;
    float impactSq = max(0.0, viewStartRadiusSq - viewStartProjection * viewStartProjection);
    float exitProjection = dot(atmLeave, viewDirection);
    if (viewStartProjection < 0.0 && exitProjection > 0.0)
    {
        chord = 2.0 * chapmanToSpace(sqrt(impactSq), 0.0, terrainView);
)glsl";
    source += fmt::format("        {} column = 0.5 * chord - cachedViewColumn;\n", columnType);
    source += props.separateRayleighMieScaleHeights
        ? "        vec3 tangentTau = mieExtinctionCoeff * column.x + rayleighExtinctionCoeff * column.y;\n"
        : "        vec3 tangentTau = extinctionCoeff * column;\n";
    // Even a shallow shell must attenuate every channel before we skip the far side.
    source += R"glsl(
        float tauMin = min(tangentTau.r, min(tangentTau.g, tangentTau.b));
        float limit = max(9.0, shell * inverseHeight);
        float opaque = smoothstep(0.75 * limit, 1.25 * limit, tauMin);
)glsl";
    if (dualSource)
    {
        // A shell-to-shell ray is symmetric. From inside, only the far
        // boundary column is missing from the full chord calculation.
        source += fmt::format(R"glsl(
        truncated = opaque > 0.0;
        if (truncated)
        {{
            {0} farColumn = qq < 0.0 ? chapmanToSpace(1.0, exitProjection, terrainView) : cachedViewColumn;
            {0} depth = max(chord - cachedViewColumn - farColumn, 0.0);
)glsl", columnType);
        source += props.separateRayleighMieScaleHeights
            ? "            fullTransmission = exp(-mieExtinctionCoeff * depth.x - rayleighExtinctionCoeff * depth.y);\n"
            : "            fullTransmission = exp(-extinctionCoeff * depth);\n";
        source += "        }\n";
    }
    source += R"glsl(
        exitProjection *= 1.0 - opaque;
    }
    vec3 transmission = vec3(1.0);
    vec3 indirectLight = vec3(0.0);
    float exitRadius = sqrt(impactSq + exitProjection * exitProjection);
    float bias = clamp((viewStartRadius - exitRadius) / shell, -1.0, 1.0);
)glsl";
    source += props.separateRayleighMieScaleHeights
        ? "    vec3 vertical = mieExtinctionCoeff / mieH + rayleighExtinctionCoeff / rayleighH;\n"
        : "    vec3 vertical = extinctionCoeff / mieH;\n";
    bool unshadowed = props.getEclipseShadowCountForLight(lightIndex) == 0 && !props.hasRingShadowForLight(lightIndex);
    if (lightIndex == 0 && unshadowed && props.lightModel != LightingModel::AtmosphereModel)
    {
        // Away from either horizon, bound the slant depth by the vertical
        // column divided by the smaller cosine. Merge low-order samples
        // toward the optical midpoint only below unit optical depth.
        source += R"glsl(
    float incidence = min(solarMu, dot(nposition, eyeDir));
    float cutoff = max(0.25, max(vertical.r, max(vertical.g, vertical.b)));
    float thin = atmosphereSegmentCount <= 3 ? smoothstep(cutoff, 1.5 * cutoff, incidence) : 0.0;
)glsl";
    }
    else
        source += "    const float thin = 0.0;\n";
    // As the planet's shadow rises through the lower half of the shell,
    // distribute samples farther up the ray. Dense air retains t^3 spacing.
    source += fmt::format("    float solarElevation = dot(atmEnter, {});\n", LightProperty(lightIndex, "direction"));
    // Inward rays concentrate samples near the surface or, for a dense grazing path,
    // nearer the middle. The minimum inward slope is 1/2 - inward^2/6.
    source += R"glsl(
    float thick = min(1.0, vertical.g);
    float inward = 1.5 * mix(1.0, max(0.0, dot(nposition, eyeDir)), thick);
    float twilight = sqrt(shell * atmosphereRadius.z);
    float day = (1.0 - thick) * smoothstep(-twilight, 0.0, solarElevation);
    vec2 spacing = bias * (bias > 0.0 ? vec2(1.0 + inward, -2.0) : vec2(1.0 - 0.5 * day, thick + 2.0 * day));
    float originProjection = viewStartProjection;
    float sampleOrigin = mix(originProjection, exitProjection, thin);
    float tangentSun = solarElevation + originProjection * cosTheta;
    int steps = thin == 1.0 ? 1 : atmosphereSegmentCount;
)glsl";
    if (unshadowed && props.lightModel == LightingModel::AtmosphereModel)
    {
        // In dense air, merge the last two outward intervals. Place the
        // split near the geometric mean of scale height and mean free path,
        // increasing the distance with the fourth root of the slant factor.
        // Retain the full path resolution for high layers lit at twilight.
        source += R"glsl(
    float altitude = max(0.0, viewStartRadius - atmosphereRadius.z);
    float depthAtEye = vertical.g * exp(-altitude * inverseHeight);
    float dense = atmosphereSegmentCount == 3 ? smoothstep(2.0, 4.0, -bias * depthAtEye)
                                             * smoothstep(-1.5 * twilight, -twilight, solarElevation) : 0.0;
    float path = shell / max(shell, distAtm);
    float split = min(1.0, sqrt(1.5 * path * sqrt(path) / max(1.0, depthAtEye)) / (shell * inverseHeight));
    if (dense == 1.0)
        steps = 2;
)glsl";
    }
    else
        source += "    const float dense = 0.0;\n    const float split = 0.0;\n";
    source += R"glsl(
    for (int i = 0; i < steps; ++i)
    {
        float t = float(i + 1) * inverseSegmentCount;
        float next = t + (spacing.x + spacing.y * t) * t * (1.0 - t);
        next = mix(next, i == 0 ? split : 1.0, dense);
        float viewEndProjection = mix(sampleOrigin, exitProjection, next);
        float viewEndRadius = sqrt(impactSq + viewEndProjection * viewEndProjection);
        float viewEndMu = viewEndProjection / viewEndRadius;
)glsl";
    source += fmt::format(R"glsl(
        {0} viewEndColumn = chapmanToSpace(viewEndRadius, abs(viewEndMu), terrainView);
        {0} depth = viewStartProjection < 0.0 && viewEndProjection > 0.0
            ? max(chord - cachedViewColumn - viewEndColumn, 0.0)
            : abs(cachedViewColumn - viewEndColumn);
        cachedViewColumn = viewEndColumn;
)glsl", columnType);
    if (props.separateRayleighMieScaleHeights)
        source += R"glsl(
        vec3 tau = mieExtinctionCoeff * depth.x + rayleighExtinctionCoeff * depth.y;
        vec3 scatterDepth = mieCoeff * depth.x + rayleighCoeff * depth.y;
)glsl";
    else
        source += R"glsl(
        vec3 tau = extinctionCoeff * depth;
        vec3 scatterDepth = (mieCoeff + rayleighCoeff) * depth;
)glsl";
    // Approximate the centroid of exp(-a*x) on [0,1] without cancellation
    // in 1/a - 1/expm1(a). Match 1/2 - a/12 near zero and 1/a at depth.
    // For a thin exponential column the median lies ln(2) scale heights
    // above its dense end. Scale the slope by 1/ln(2) in that limit.
    source += R"glsl(
        float a = tau.g + (viewEndRadius - viewStartRadius) * inverseHeight * mix(1.0, 1.442695, thin);
        a *= 1.0 + dense / 3.0;
        float sampleFraction = 0.5 - 0.5 * a / (2.0 + sqrt(16.0 + a * a));
        float sampleProjection = mix(viewStartProjection, viewEndProjection, sampleFraction);
        rq = tangentSun - sampleProjection * cosTheta;
        float sampleRadiusSq = impactSq + sampleProjection * sampleProjection;
        vec3 sunVisibility = vec3(1.0);
)glsl";
    if (!unshadowed)
        source += "        vec3 atmSamplePointSun = atmEnter + (sampleProjection - originProjection) * viewDirection;\n";
    source += AtmosphereShadows(props, lightIndex);
    // Hillaire eq. 10: direct and diffuse sources share the analytic
    // integral. Planetary occlusion is already included in Psi_ms.
    source += R"glsl(
        float localRadius = sqrt(sampleRadiusSq);
        float localMu = rq / localRadius;
        vec2 uv = atmosphereUV(localRadius, localMu);
        vec4 psi = diffuseTransfer(uv);
        vec3 tr = exp(-tau);
        // The linear thin limit is a lower bound for the full integral.
        vec3 integral = max(1.0 - 0.5 * tau, (1.0 - tr) / max(tau, vec3(1.0e-3)));
        vec3 weight = sunVisibility * transmission * integral;
        transmission *= tr;
        indirectLight += psi.rgb * mix(1.0, phMie, psi.a) * scatterDepth * weight;
        vec3 direct = transmittanceToSun(localRadius, localMu) * weight;
)glsl";
    source += props.separateRayleighMieScaleHeights
        ? "        mieScatteredLight += direct * depth.x;\n"
          "        rayleighScatteredLight += direct * depth.y;\n"
        : "        scatteredLight += direct * depth;\n";
    source += R"glsl(
        viewStartRadius = viewEndRadius;
        viewStartProjection = viewEndProjection;
    }
)glsl";
    source += dualSource
        ? "    vec3 ex = truncated ? fullTransmission : transmission;\n"
        : "    vec3 ex = transmission;\n";
    return source;
}


std::string
SingleScatteringIntegral(const ShaderProperties& props, unsigned int lightIndex)
{
    std::string source;
    std::string_view columnType = props.separateRayleighMieScaleHeights ? "vec2"sv : "float"sv;

    source += "    vec3 atmStep = (atmLeave - atmEnter) * inverseSegmentCount;\n";
    source += "    float stepLength = distAtm * inverseSegmentCount;\n";
    source += "    vec3 segmentStart = atmEnter;\n";
    source += "    float odAtm = 0.0;\n";
    if (props.separateRayleighMieScaleHeights)
        source += "    float rayleighOdAtm = 0.0;\n";
    source += "    float planetRadiusSq = atmosphereRadius.z * atmosphereRadius.z;\n";
    source += "    float shadowAngularWidth = min(0.2, sqrt(2.0 / (atmosphereRadius.z * mieH)));\n";
    source += "    float shadowWidth = (atmosphereRadius.x + atmosphereRadius.z) * 0.5 * shadowAngularWidth;\n";
    source += "    float atmosphereBoundaryGrazing = sqrt(1.5707963267948966 * atmosphereRadius.x * mieH);\n";
    source += fmt::format("    {0} cachedViewColumn = {0}(0.0);\n", columnType);
    source += "    bool cachedViewInward = false;\n";
    source += "    bool viewColumnValid = false;\n";
    if (props.separateRayleighMieScaleHeights)
    {
        source += "    float mieBoundaryDensity = exp(min((atmosphereRadius.z - atmosphereRadius.x) * mieH, 0.0));\n";
        source += "    float mieBoundaryColumnScale = (mieBoundaryDensity / mieH) * atmosphereBoundaryGrazing;\n";
        source += "    float rayleighBoundaryGrazing = sqrt(1.5707963267948966 * atmosphereRadius.x * rayleighH);\n";
        source += "    float rayleighBoundaryDensity = exp(min((atmosphereRadius.z - atmosphereRadius.x) * rayleighH, 0.0));\n";
        source += "    float rayleighBoundaryColumnScale = (rayleighBoundaryDensity / rayleighH) * rayleighBoundaryGrazing;\n";
    }
    else
    {
        source += "    vec3 invExtinction = 1.0 / max(extinctionCoeff, vec3(1.0e-18));\n";
    }
    source += "    for (int i = 0; i < atmosphereSegmentCount; ++i)\n";
    source += "    {\n";
    source += "        float viewEndProjection = viewStartProjection + stepLength;\n";
    source += "        float viewEndRadiusSq = max(1.0e-12, viewStartRadiusSq + stepLength * (2.0 * viewStartProjection + stepLength));\n";
    source += "        float viewEndRadius = sqrt(viewEndRadiusSq);\n";
    source += "        float viewEndMu = viewEndProjection / viewEndRadius;\n";
    source += "        bool viewInward = viewEndRadiusSq < viewStartRadiusSq;\n";
    source += fmt::format("        {} viewStartColumn;\n", columnType);
    source += "        if (viewColumnValid && viewInward == cachedViewInward)\n";
    source += "            viewStartColumn = cachedViewColumn;\n";
    source += "        else\n";
    auto viewColumn = usesAtmosphericLighting(props) ? "viewColumnToSpace" : "chapmanToSpace";
    source += fmt::format("            viewStartColumn = {}(viewStartRadius, viewInward ? -viewStartMu : viewStartMu);\n", viewColumn);
    source += fmt::format("        {} viewEndColumn = {}(viewEndRadius, "
                          "viewInward ? -viewEndMu : viewEndMu);\n", columnType, viewColumn);
    source += fmt::format("        {} viewSegmentDepth = max(viewInward ? "
                          "viewEndColumn - viewStartColumn : viewStartColumn - viewEndColumn, 0.0);\n",
                          columnType);
    if (props.separateRayleighMieScaleHeights)
    {
        source += "        float segmentDepth = viewSegmentDepth.x;\n";
        source += "        float rayleighSegmentDepth = viewSegmentDepth.y;\n";
    }
    else
        source += "        float segmentDepth = viewSegmentDepth;\n";
    source += "        cachedViewColumn = viewEndColumn;\n";
    source += "        cachedViewInward = viewInward;\n";
    source += "        viewColumnValid = true;\n";
    source += "        vec3 atmSamplePointSun = segmentStart + atmStep * 0.5;\n";
    source += "        rq = dot(atmSamplePointSun, " + LightProperty(lightIndex, "direction") + ");\n";
    source += "        float sampleRadiusSq = dot(atmSamplePointSun, atmSamplePointSun);\n";
    if (usesAtmosphericLighting(props))
        source += "        vec3 sunVisibility = vec3(solarVisibility(sampleRadiusSq, rq, shadowWidth));\n";
    else
    {
        source += "        float horizonDistance = sqrt(max(0.0, sampleRadiusSq - planetRadiusSq));\n";
        source += "        vec3 sunVisibility = vec3(smoothstep(-shadowWidth, shadowWidth, rq + horizonDistance));\n";
    }
    source += AtmosphereShadows(props, lightIndex);
    source += "        if (any(greaterThan(sunVisibility, vec3(0.0))))\n";
    source += "        {\n";
    source += "            qq = sampleRadiusSq - atmosphereRadius.y;\n";
    source += "            d = sqrt(max(rq * rq - qq, 0.0));\n";
    source += "            float sampleRadius = sqrt(sampleRadiusSq);\n";
    source += "            float sampleMu = rq / sampleRadius;\n";
    source += "            float boundaryMu = d / atmosphereRadius.x;\n";
    source += fmt::format("            {} sunColumn = {}(sampleRadius, sampleMu);\n", columnType,
                          usesAtmosphericLighting(props) ? "solarColumn" : "chapmanToSpace");
    source += "            float odSun;\n";
    source += props.separateRayleighMieScaleHeights
        ? SeparateAtmosphereScatteringAccumulation()
        : LegacyAtmosphereScatteringAccumulation();
    source += "        }\n";
    source += "        odAtm += segmentDepth;\n";
    if (props.separateRayleighMieScaleHeights)
        source += "        rayleighOdAtm += rayleighSegmentDepth;\n";
    source += "        segmentStart += atmStep;\n";
    source += "        viewStartRadiusSq = viewEndRadiusSq;\n";
    source += "        viewStartProjection = viewEndProjection;\n";
    source += "        viewStartRadius = viewEndRadius;\n";
    source += "        viewStartMu = viewEndMu;\n";
    source += "    }\n";
    source += props.separateRayleighMieScaleHeights
        ? "    vec3 ex = exp(-mieExtinctionCoeff * odAtm - rayleighExtinctionCoeff * rayleighOdAtm);\n"
        : "    vec3 ex = exp(-extinctionCoeff * odAtm);\n";
    return source;
}


std::string
AtmosphericEffects(const ShaderProperties& props, unsigned int lightIndex)
{
    std::string source = R"glsl({
    float rq = dot(eyePosition, eyeDir);
    float qq = dot(eyePosition, eyePosition) - atmosphereRadius.y;
    float d = sqrt(max(rq * rq - qq, 0.0));
    vec3 atmEnter = eyePosition + min(0.0, (-rq + d)) * eyeDir;
)glsl";
    source += usesDisplacedAtmosphere(props)
        ? "    vec3 atmLeave = atmospherePosition;\n"
        : "    vec3 atmLeave = nposition;\n";
    if (usesDisplacedAtmosphere(props) ||
        (usesAtmosphericLighting(props) && props.effects == LightingEffects::CloudLighting))
    {
        // A peak or cloud above the shell can be in front of the air or beyond its far edge.
        source += R"glsl(
    if (dot(atmLeave, atmLeave) > atmosphereRadius.y)
        atmLeave = dot(atmLeave, eyeDir) >= 0.0 ? atmEnter : eyePosition - max(0.0, rq + d) * eyeDir;
)glsl";
    }
    source += R"glsl(
    float distAtm = length(atmEnter - atmLeave);
    vec3 viewDirection = -eyeDir;
    float inverseSegmentCount = 1.0 / float(atmosphereSegmentCount);
    float viewStartRadiusSq = dot(atmEnter, atmEnter);
    float viewStartProjection = dot(atmEnter, viewDirection);
    float viewStartRadius = sqrt(viewStartRadiusSq);
    float viewStartMu = viewStartProjection / viewStartRadius;
)glsl";
    if (props.separateRayleighMieScaleHeights)
    {
        source += "    vec3 mieScatteredLight = vec3(0.0);\n";
        source += "    vec3 rayleighScatteredLight = vec3(0.0);\n";
        source += "    vec3 mieExtinctionCoeff = max(mieExtinction, vec3(0.0));\n";
        source += "    vec3 rayleighExtinctionCoeff = max(extinctionCoeff - mieExtinctionCoeff, vec3(0.0));\n";
    }
    else
        source += "    vec3 scatteredLight = vec3(0.0);\n";

    source += "    vec3 lightColor = " + LightProperty(lightIndex, "color") + ";\n";
    source += "    float cosTheta = dot(eyeDir, " + LightProperty(lightIndex, "direction") + ");\n";
    source += ScatteringPhaseFunctions(props);
    source += props.multipleScattering
        ? MultipleScatteringIntegral(props, lightIndex)
        : SingleScatteringIntegral(props, lightIndex);
    source += props.separateRayleighMieScaleHeights
        ? "    vec3 integratedLight = lightColor * (phRayleigh * rayleighCoeff * rayleighScatteredLight + phMie * mieCoeff * mieScatteredLight);\n"
        : "    vec3 integratedLight = (phRayleigh * rayleighCoeff + phMie * mieCoeff) * lightColor * scatteredLight;\n";
    // The phase functions integrate to 4*pi; lightColor is irradiance/pi.
    if (props.multipleScattering)
        source += "    integratedLight = 0.25 * (integratedLight + lightColor * indirectLight);\n";
    else if (lightIndex != 0 || util::is_set(props.texUsage, TexUsage::ScatteringFallback))
        source += "    integratedLight *= 0.25;\n";
    if (lightIndex == 0)
        source += "    scatterEx = ex;\n    scatterColor = integratedLight;\n";
    else
        source += "    scatterColor += reflectedWeight * integratedLight;\n";

    source += "}\n";

    return source;
}

std::string
AtmosphericEffects(const ShaderProperties& props)
{
    std::string source = "vec3 scatterEx;\nvec3 scatterColor;\n";
    source += AtmosphericEffects(props, 0);
    if (usesPlanetshine(props))
    {
        // Skip the second integral where sunlight overwhelms reflected light.
        source += "vec3 reflected = " + LightProperty(1, "color") + ";\n";
        source += R"glsl(
float reflectedMax = max(reflected.r, max(reflected.g, reflected.b));
float directMax = max(scatterColor.r, max(scatterColor.g, scatterColor.b));
float reflectedWeight = 1.0 - smoothstep(32.0, 64.0, directMax / max(reflectedMax, 1.0e-30));
if (reflectedWeight > 0.0)
)glsl";
        source += AtmosphericEffects(props, 1);
    }
    return source;
}


std::string
AtmosphericTransmission(const ShaderProperties& props)
{
    std::string_view columnType = props.separateRayleighMieScaleHeights ? "vec2"sv : "float"sv;
    std::string source = R"glsl({
    float rq = dot(eyePosition, eyeDir);
    float qq = dot(eyePosition, eyePosition) - atmosphereRadius.y;
    float d = sqrt(max(rq * rq - qq, 0.0));
    vec3 atmEnter = eyePosition + min(0.0, -rq + d) * eyeDir;
    vec3 viewDirection = -eyeDir;
    float enterRadius = max(length(atmEnter), 1.0e-6);
    float leaveRadius = max(length(nposition), 1.0e-6);
)glsl";
    source += fmt::format(R"glsl(
    {0} enterColumn = {1}(enterRadius,
                                       dot(atmEnter, viewDirection) / enterRadius);
    {0} leaveColumn = {1}(leaveRadius,
                                       dot(nposition, viewDirection) / leaveRadius);
    {0} opticalDepth = max(enterColumn - leaveColumn, 0.0);
)glsl", columnType, usesAtmosphericLighting(props) ? "viewColumnToSpace" : "chapmanToSpace");
    if (props.separateRayleighMieScaleHeights)
    {
        source += R"glsl(
        vec3 mieExtinctionCoeff = max(mieExtinction, vec3(0.0));
        vec3 rayleighExtinctionCoeff = max(extinctionCoeff - mieExtinctionCoeff, vec3(0.0));
        scatterEx = exp(-mieExtinctionCoeff * opticalDepth.x -
                        rayleighExtinctionCoeff * opticalDepth.y);
)glsl";
    }
    else
    {
        source += "    scatterEx = exp(-extinctionCoeff * opticalDepth);\n";
    }
    source += "}\n";
    return source;
}


std::string
ScatteringConstantDeclarations(const ShaderProperties& props)
{
    std::string source;

    source += DeclareUniform("atmosphereRadius", Shader_Vector3);
    if (needsTransmission(props))
        source += DeclareUniform("solidRadius", Shader_Float);
    if (util::is_set(props.texUsage, TexUsage::MeshScattering))
        source += DeclareUniform("modelUnitsPerRadius", Shader_Float);
    if (usesDisplacedAtmosphere(props))
        source += DeclareUniform("hasAtmosphereShell", Shader_Integer);
    source += DeclareUniform("atmosphereSegmentCount", Shader_Integer);
    source += DeclareUniform("atmosphereExtinctionThreshold", Shader_Float);
    source += DeclareUniform("mieCoeff", Shader_Vector3);
    if (props.separateRayleighMieScaleHeights)
        source += DeclareUniform("mieExtinction", Shader_Vector3);
    if (props.multipleScattering)
        source += "uniform highp sampler2D multipleScatteringTex;\n";
    source += DeclareUniform("mieH", Shader_Float);
    source += DeclareUniform("mieK", Shader_Float);
    source += DeclareUniform("rayleighCoeff", Shader_Vector3);
    if (props.separateRayleighMieScaleHeights)
        source += DeclareUniform("rayleighH", Shader_Float);
    source += DeclareUniform("extinctionCoeff", Shader_Vector3);
    source += ChapmanOpticalDepth(props);
    if (props.multipleScattering)
    {
        source += fmt::format("const float diffuseSize = {}.0;\n", celestia::engine::ScatterLutSize);
        source += R"glsl(
vec2 atmosphereUV(float r, float mu)
{
    float h = (r - atmosphereRadius.z) / (atmosphereRadius.x - atmosphereRadius.z);
    return vec2(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), sqrt(clamp(h, 0.0, 1.0)));
}

vec3 groundIrradiance(float u)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    vec2 pixel = vec2(u * (diffuseSize - 1.0) + 0.5, size.y - 0.5);
    return textureLod(multipleScatteringTex, pixel / size, 0.0).rgb;
}

vec4 diffuseTransfer(vec2 uv)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    vec2 pixel = uv * (diffuseSize - 1.0) + vec2(0.5, size.x + 0.5);
    return textureLod(multipleScatteringTex, pixel / size, 0.0);
}

vec3 lookupSolarTransmission(vec2 uv)
{
    vec2 size = vec2(textureSize(multipleScatteringTex, 0));
    return textureLod(multipleScatteringTex, (uv * (size.x - 1.0) + 0.5) / size, 0.0).rgb;
}
)glsl";
    }
    if (usesSolarLutOnly(props))
    {
        source += R"glsl(
vec3 transmittanceToSun(float r, float mu)
{
    return lookupSolarTransmission(atmosphereUV(r, mu));
}
)glsl";
    }
    else if (props.multipleScattering || (needsTransmission(props) && props.lightModel != LightingModel::AtmosphereModel))
    {
        source += R"glsl(
vec3 transmittanceToSun(float r, float mu)
{
    float width = 0.5 * (atmosphereRadius.x + atmosphereRadius.z) * min(0.2, sqrt(2.0 / (atmosphereRadius.z * mieH)));
)glsl";
        // The table includes the datum's shadow. With lower terrain, use it
        // only where that shadow has not yet begun to attenuate sunlight.
        if (props.multipleScattering)
            source += R"glsl(
    float base = atmosphereRadius.z;
    if (r >= base && (solidRadius == base || r * mu + sqrt(max(0.0, r * r - base * base)) >= width))
        return lookupSolarTransmission(atmosphereUV(r, mu));
)glsl";
        source += R"glsl(
    float visibility = solarVisibility(r * r, r * mu, width);
    if (visibility == 0.0)
        return vec3(0.0);
    float topMu = sqrt(max(0.0, atmosphereRadius.y - r * r * (1.0 - mu * mu))) / atmosphereRadius.x;
)glsl";
        source += props.separateRayleighMieScaleHeights ? "    vec2" : "    float";
        source += " depth = max(solarColumn(r, mu) - chapmanToSpace(atmosphereRadius.x, topMu), 0.0);\n";
        source += props.separateRayleighMieScaleHeights
            ? "    return visibility * exp(-mieExtinction * depth.x - (extinctionCoeff - mieExtinction) * depth.y);\n"
            : "    return visibility * exp(-extinctionCoeff * depth);\n";
        source += "}\n";
    }

    return source;
}


std::string
TextureSamplerDeclarations(const ShaderProperties& props)
{
    std::string source;

    // Declare texture samplers
    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
    {
        source += DeclareUniform("diffTex", Shader_Sampler2D);
    }

    if (util::is_set(props.texUsage, TexUsage::NormalTexture))
    {
        source += DeclareUniform("normTex", Shader_Sampler2D);
    }

    if (util::is_set(props.texUsage, TexUsage::SpecularTexture))
    {
        source += DeclareUniform("specTex", Shader_Sampler2D);
    }

    if (util::is_set(props.texUsage, TexUsage::NightTexture))
    {
        source += DeclareUniform("nightTex", Shader_Sampler2D);
    }

    if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
    {
        source += DeclareUniform("emissiveTex", Shader_Sampler2D);
    }

    if (util::is_set(props.texUsage, TexUsage::OverlayTexture))
    {
        source += DeclareUniform("overlayTex", Shader_Sampler2D);
    }
    if (util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture))
        source += DeclareUniform("groundAlbedoTex", Shader_Sampler2D);

    if (util::is_set(props.texUsage, TexUsage::ShadowMapTexture))
        source += DeclareUniform("shadowMapTex0", Shader_Sampler2DShadow);

    return source;
}


std::string
TextureCoordDeclarations(const ShaderProperties& props, ShaderInOut inOut)
{
    std::string source;

    auto declare = inOut == Shader_In ? DeclareInput : DeclareOutput;

    // Nonzero where a map has a page.
    if (util::is_set(props.texUsage, TexUsage::RegionSurface | TexUsage::RegionNormal | TexUsage::RegionAlbedo))
        source += "uniform highp vec3 regionLoaded;\n";
    if (props.regionalSlopes)
    {
        source += declare("slopeCoverage", Shader_Float);
        if (inOut == Shader_Out)
            source += celestia::engine::RegionCoverage;
    }
    if (inOut == Shader_In && util::is_set(props.texUsage, TexUsage::RegionSurface) &&
        !util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += DeclareUniform("uncoveredColor", Shader_Vector3);
    for (unsigned i = 0; i < RegionMaps.size(); ++i)
    {
        if (!util::is_set(props.texUsage, RegionMaps[i]))
            continue;
        source += declare(fmt::format("regionUV{}", i), Shader_Vector2);
        source += inOut == Shader_In ? DeclareUniform(fmt::format("regionTex{}", i), Shader_Sampler2D)
                                     : DeclareUniform(fmt::format("regionTransform{}", i), Shader_Vector4);
    }

    if (props.hasTextureCoordTransform())
    {
        // Texture coordinate transforms may be different per texture, so
        // output separate texture coordinates
        if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
            source += declare("diffTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::NormalTexture))
            source += declare("normTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::SpecularTexture))
            source += declare("specTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::NightTexture))
            source += declare("nightTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
            source += declare("emissiveTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::OverlayTexture))
            source += declare("overlayTexCoord", Shader_Vector2);
        if (util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture))
            source += declare("groundTexCoord", Shader_Vector3);
    }
    else if (util::is_set(props.texUsage, TransformableTexturesMask))
    {
        source += declare("diffTexCoord", Shader_Vector2);
    }

    if (util::is_set(props.texUsage, TexUsage::ShadowMapTexture))
    {
        source += declare("shadowTexCoord0", Shader_Vector4);
        source += declare("cosNormalLightDir", Shader_Float);
    }

    return source;
}

std::string
PointSizeDeclaration()
{
    std::string source;
    source += DeclareOutput("pointFade", Shader_Float);
    source += DeclareUniform("pointScale", Shader_Float);
    source += DeclareAttribute("in_PointSize", Shader_Float, CelestiaGLProgram::PointSizeAttributeIndex);
    return source;
}

std::string
PointSizeCalculation()
{
    std::string source;
    source += "float ptSize = pointScale * in_PointSize / length(vec3(ModelViewMatrix * in_Position));\n";
    source += "pointFade = min(1.0, ptSize * ptSize);\n";
    source += "gl_PointSize = ptSize;\n";

    return source;
}

std::string
StaticPointSize()
{
    std::string source;
    source += "pointFade = 1.0;\n";
    source += "gl_PointSize = in_PointSize * pointScale;\n";
    return source;
}

std::string
LineDeclaration()
{
    std::string source;
    source += DeclareAttribute("in_PositionNext", Shader_Vector4, CelestiaGLProgram::NextVCoordAttributeIndex);
    source += DeclareAttribute("in_ScaleFactor", Shader_Float, CelestiaGLProgram::ScaleFactorAttributeIndex);
    source += DeclareAttribute("in_LineSide", Shader_Float, CelestiaGLProgram::LineSideAttributeIndex);
    source += DeclareUniform("lineWidthX", Shader_Float);
    source += DeclareUniform("lineWidthY", Shader_Float);
    source += DeclareOutput("lineU", Shader_Float);
    return source;
}

std::string
LineFragmentDeclaration()
{
    std::string source;
    source += DeclareInput("lineU", Shader_Float);
    source += DeclareUniform("lineEdge", Shader_Float);
    return source;
}

std::string
CalculateShadow(const ShaderProperties& props)
{
    std::string source;
    const bool local = props.hasLocalShadowMap();
    if (local)
        source += "uniform float shadowBiasScale;\n";
    if (local && !util::is_set(props.texUsage, TexUsage::MeshOnlyShadowMap))
        source += R"glsl(
uniform vec3 localShadowNear;
uniform mat4 ShadowMatrix0;
vec3 shadowDx;
vec3 shadowDy;
float sampleLocalShadow(vec3 shadowPosition, vec2 depthGradient, float bias, float normalLightCosine, int left)
{
    // Allow for subpixel rasterization on steep slopes. Limit the allowance
    // to 2.5 cm along the normal, with a finite cap at grazing incidence.
    float slope = abs(depthGradient.x) + abs(depthGradient.y);
    float slopeBias = slope / (256.0 * shadowMapSize);
    bias = max(bias, min(slopeBias, shadowBiasScale * 0.000025 / max(abs(normalLightCosine), 0.1)));
    // Anchor 2x2 comparison groups to the map. Regrouping a texel as the
    // receiver moves would abruptly change its reference depth on slopes.
    vec2 position = shadowPosition.xy * shadowMapSize;
    vec2 center = floor(position - 0.5) + 0.5;
    vec2 first = 2.0 * floor((center - 1.0) * 0.5) + 0.5;
    vec2 weights[3];
    vec2 taps[3];
    vec2 total = vec2(0.0);
    vec2 last = vec2(shadowMapSize - 0.5);
    // The separable 4x4 kernel overlaps at most three pairs per axis.
    for (int i = 0; i < 3; ++i)
    {
        vec2 lower = first + float(2 * i);
        vec2 d = (lower - position) * 0.5;
        vec2 a = max(vec2(0.0), 1.0 - d * d);
        vec2 b = max(vec2(0.0), 1.0 - (d + 0.5) * (d + 0.5));
        weights[i] = a * a + b * b;
        taps[i] = clamp(lower + b * b / max(weights[i], vec2(1.0e-12)), vec2(0.5), last);
        total += weights[i];
    }
    vec2 dimensions = vec2(textureSize(shadowMapTex0, 0));
    float visibility = 0.0;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
        {
            vec2 lower = first + vec2(2 * x, 2 * y);
            vec2 uv = vec2(taps[x].x + float(left), taps[y].y) / dimensions;
            // All four comparisons share one reference. Use the shallowest
            // receiver depth in the footprint, never behind the receiver.
            vec2 nearest = clamp(lower + step(depthGradient, vec2(0.0)), vec2(0.5), last);
            float offset = min(0.0, dot(nearest - position, depthGradient)) / shadowMapSize;
            float weight = weights[x].x * weights[y].y / (total.x * total.y);
            visibility += weight * textureLod(shadowMapTex0, vec3(uv, shadowPosition.z - bias + offset), 0.0);
        }
    // The shared reference can miss a close parallel blocker on a
    // slope. Check the central four texels at their own plane depths.
    float coverage = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
        {
            vec2 inner = center + vec2(x, y);
            vec2 blend = 1.0 - abs(inner - position);
            inner = clamp(inner, vec2(0.5), last);
            vec2 innerUV = (inner + vec2(float(left), 0.0)) / dimensions;
            float depth = shadowPosition.z + dot(inner - position, depthGradient) / shadowMapSize;
            coverage += blend.x * blend.y * (1.0 - textureLod(shadowMapTex0, vec3(innerUV, depth - bias), 0.0));
        }
    return visibility * (1.0 - smoothstep(0.75, 1.0, coverage));
}
// A pixel can span more texels than the filter, so shadow edges would jump by whole
// pixels. Spread four samples over both sides of the pixel. The map is only drawn
// 11 texels beyond its receivers, so limit the span to 24 texels.
float filterLocalShadow(vec3 position, vec3 dx, vec3 dy, vec2 depthGradient, float bias, float normalLightCosine, int left)
{
    float x = length(dx.xy);
    float y = length(dy.xy);
    float texels = (max(x, y) + min(x, y) / 3.0) * shadowMapSize;
    // Keep one copy of the filter kernel in the loop on mobile GPUs.
    int count = texels <= 2.0 ? 1 : 4;
    float scale = 3.0 / max(24.0, texels);
    vec3 a = (3.0 * dx + dy) * scale;
    vec3 b = (dx - 3.0 * dy) * scale;
    float visibility = 0.0;
    for (int i = 0; i < count; ++i)
    {
        vec3 p = count == 1 ? position :
                 i == 0 ? position + a : i == 1 ? position - a :
                 i == 2 ? position + b : position - b;
        visibility += sampleLocalShadow(p, depthGradient, bias, normalLightCosine, left);
    }
    return visibility / float(count);
}
)glsl"sv;
    source += R"glsl(
float calculateShadow(float normalLightCosine)
{
)glsl"sv;
    if (local)
    {
        // Both displaced and smooth planets sample a mesh-only map. Extrapolating
        // their surface across filter taps at grazing angles creates false bands.
        const bool meshOnly = util::is_set(props.texUsage, TexUsage::MeshOnlyShadowMap);
        if (!meshOnly)
            source += R"glsl(
    vec3 dx = mat3(ShadowMatrix0) * shadowDx;
    vec3 dy = mat3(ShadowMatrix0) * shadowDy;
    float determinant = dx.x * dy.y - dx.y * dy.x;
    vec2 depthGradient = abs(determinant) > 1.0e-20 ?
        vec2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / determinant :
        vec2(0.0);
    vec3 shadowPosition = (ShadowMatrix0 * shadowTexCoord0).xyz;
)glsl"sv;
        else
            source += "    vec3 shadowPosition = shadowTexCoord0.xyz + vec3(0.5);\n";
        source += R"glsl(
    // A local shadow map has no authority outside its light-space volume.
    if (any(lessThan(shadowPosition, vec3(0.0))) ||
        any(greaterThan(shadowPosition, vec3(1.0))))
        return 1.0;
    // Keep the 2.5 cm minimum independent of distant casters, with four
    // depth24 steps as a precision floor.
    float biasKm = max(0.02 * (1.0 - normalLightCosine) / shadowMapSize, 0.000025);
    float bias = max(shadowBiasScale * biasKm, 4.0 / 16777215.0);
)glsl"sv;
        if (meshOnly)
            return source + R"glsl(
    // Four linear comparisons integrate the same two-texel box at constant depth.
    vec2 h = vec2(0.5, -0.5) / shadowMapSize;
    float z = shadowPosition.z - bias;
    return 0.25 * (texture(shadowMapTex0, vec3(shadowPosition.xy + h.xx, z)) +
                   texture(shadowMapTex0, vec3(shadowPosition.xy + h.xy, z)) +
                   texture(shadowMapTex0, vec3(shadowPosition.xy + h.yx, z)) +
                   texture(shadowMapTex0, vec3(shadowPosition.xy + h.yy, z)));
}
)glsl";
        return source + R"glsl(
    // Fade to the wide map at the border of the near map.
    vec2 nearPosition = (shadowPosition.xy - localShadowNear.xy) * localShadowNear.z + 0.5;
    vec2 border = min(nearPosition, 1.0 - nearPosition);
    float nearWeight = localShadowNear.z > 0.0 ?
        smoothstep(0.0, 0.05, min(border.x, border.y) - 11.0 / shadowMapSize) : 0.0;
    vec2 shadow = vec2(0.0);
    if (nearWeight < 1.0)
        shadow.x = filterLocalShadow(shadowPosition, dx, dy, depthGradient, bias, normalLightCosine, 0);
    if (nearWeight > 0.0)
    {
        dx.xy *= localShadowNear.z;
        dy.xy *= localShadowNear.z;
        shadow.y = filterLocalShadow(vec3(nearPosition, shadowPosition.z), dx, dy,
                                     depthGradient / localShadowNear.z,
                                     bias, normalLightCosine, int(shadowMapSize));
    }
    return mix(shadow.x, shadow.y, nearWeight);
}
)glsl";
    }
    source += R"glsl(
    float texelSize = 1.0 / shadowMapSize;
    float s = 0.0;
    float bias = max(0.005 * (1.0 - normalLightCosine), 0.0005);
)glsl"sv;
    float boxFilterWidth = static_cast<float>(ShadowSampleKernelWidth) - 1.0f;
    float firstSample = -boxFilterWidth / 2.0f;
    float lastSample = firstSample + boxFilterWidth;
    float sampleWeight = 1.0f / static_cast<float>(ShadowSampleKernelWidth * ShadowSampleKernelWidth);
    source += fmt::format("    for (float y = {:f}; y <= {:f}; y += 1.0)\n", firstSample, lastSample);
    source += fmt::format("        for (float x = {:f}; x <= {:f}; x += 1.0)\n", firstSample, lastSample);
    // Modern GLSL hardware compare: returns single float (PCF result when
    // GL_LINEAR filter + GL_COMPARE_REF_TO_TEXTURE). The bias is subtracted
    // from the reference depth so a fragment stays lit when it is within
    // bias of the stored depth, matching the acne-avoidance direction.
    source += "            s += texture(shadowMapTex0, shadowTexCoord0.xyz + vec3(x * texelSize, y * texelSize, -bias));\n";
    source += fmt::format("    return s * {:f};\n", sampleWeight);
    source += "}\n";
    return source;
}

std::string
ReadShaderFile(const std::filesystem::path &path)
{
    std::ifstream in(path);
    if (!in)
    {
        GetLogger()->error("Failed to open {}.\n", path);
        return {};
    }

    std::ostringstream s;
    s << in.rdbuf();

    if (s.fail() || (in.fail() && !in.eof()))
    {
        GetLogger()->error("Failed to read {}.\n", path);
        return {};
    }

    return std::move(s).str();
}

GLProgram
CreateErrorProgram(bool fisheyeEnabled, GLShaderStatus& status)
{
    auto builder = GLProgramBuilder::create(status);
    if (status != GLShaderStatus::OK)
        return GLProgram{};

    if (auto vs = GLVertexShader::create(fmt::format("{}{}{}{}{}\n",
                                                     VersionHeader,
                                                     CommonHeader,
                                                     VertexHeader,
                                                     VPFunction(fisheyeEnabled),
                                                     errorVertexShaderSource),
                                         status);
        status == GLShaderStatus::OK)
    {
        builder.attach(std::move(vs));
    }
    else
    {
        return GLProgram{};
    }

    if (auto fs = GLFragmentShader::create(fmt::format("{}{}{}{}\n",
                                                       VersionHeader,
                                                       CommonHeader,
                                                       FragmentHeader,
                                                       errorFragmentShaderSource),
                                           status);
        status == GLShaderStatus::OK)
    {
        builder.attach(std::move(fs));
    }
    else
    {
        return GLProgram{};
    }


    GLProgram program = builder.link(status);
    if (status != GLShaderStatus::OK)
    {
        if (g_shaderLogFile != nullptr)
            *g_shaderLogFile << "Failed to create error shader!\n";

        return GLProgram{};
    }

    return program;
}

constexpr std::string_view
InPrimitive(GLint prim)
{
    switch (prim)
    {
    case GL_POINTS:
        return "points"sv;
    case GL_LINES:
        return "lines"sv;
    case GL_LINES_ADJACENCY:
        return "lines_adjacency"sv;
    case GL_TRIANGLES:
        return "triangles"sv;
    case GL_TRIANGLES_ADJACENCY:
        return "triangles_adjacency"sv;
    default:
        return "invalid"sv;
    }
}

constexpr std::string_view
OutPrimitive(GLint prim)
{
    switch (prim)
    {
    case GL_POINTS:
        return "points"sv;
    case GL_LINE_STRIP:
        return "line_strip"sv;
    case GL_TRIANGLE_STRIP:
        return "triangle_strip"sv;
    default:
        return "invalid"sv;
    }
}

std::string_view
surfaceShaderVersion(const ShaderProperties& props)
{
    if (util::is_set(props.texUsage, TexUsage::Terrain) && props.hasSelfShadows())
    {
#ifdef GL_ES
        if (gl::checkVersion(gl::GLES_3_1))
            return "#version 310 es\n"sv;
#else
        if (gl::checkVersion(gl::GL_4_0))
            return "#version 400\n"sv;
#endif
    }
    return VersionHeader;
}

GLVertexShader
buildVertexShader(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string source(surfaceShaderVersion(props));
    source += "// buildVertexShader\n";
    source += "/***************************************************\n";
    source += fmt::format(
R"glsl(
    usesShadows = {}
    usesTangentSpaceLighting = {}
    hasEclipseShadows = {}
    hasRingShadows = {}
    hasSelfShadows = {}
    hasCloudShadows = {}
    hasSpecular = {}
    hasScattering = {}
    isViewDependent = {}
    lightModel = {:x}
)glsl",
    props.usesShadows(),
    props.usesTangentSpaceLighting(),
    props.hasEclipseShadows(),
    props.hasRingShadows(),
    props.hasSelfShadows(),
    props.hasCloudShadows(),
    props.hasSpecular(),
    props.hasScattering(),
    props.isViewDependent(),
    static_cast<std::uint16_t>(props.lightModel));
    source += "***************************************************/\n";
    source += CommonHeader;
    source += VertexHeader;
    const bool terrain = util::is_set(props.texUsage, TexUsage::Terrain);
    source += terrain ? celestia::engine::TerrainAttributes : (props.animatedMesh ? AnimatedAttribs : CommonAttribs);
    if (props.lightModel == LightingModel::GltfModel)
    {
        source += DeclareAttribute("in_Tangent", Shader_Vector4, CelestiaGLProgram::TangentAttributeIndex);
        source += celestia::engine::gltf::VertexDeclarations;
    }
    if (props.hasSelfShadows())
    {
        source += celestia::engine::TerrainShadowWidth;
        source += celestia::engine::TerrainShadow;
    }
    source += TextureTransformUniforms(props);

    source += DeclareLights(props);
    source += TextureCoordDeclarations(props, Shader_Out);
    source += DeclareUniform("texCoordOffset", Shader_Float);

    if (props.usePointSize())
        source += PointSizeDeclaration();

    // At the limb, MSAA can extrapolate a pixel-center normal onto the sunlit side.
    if (props.lightModel != LightingModel::ParticleDiffuseModel)
        source += "centroid " + DeclareOutput("normal", Shader_Vector3);

    if (props.usesTangentSpaceLighting())
    {
        if (!terrain)
            source += DeclareAttribute("in_Tangent", Shader_Vector3, CelestiaGLProgram::TangentAttributeIndex);
        source += DeclareOutput("tangent", Shader_Vector3);
    }

    if (props.lightModel == LightingModel::UnlitModel && util::is_set(props.texUsage, TexUsage::VertexColors))
        source += DeclareOutput("diff", Shader_Vector4);

    if (needsNormalizedPosition(props) || props.hasRingShadows())
    {
        if (props.hasScattering())
            source += "centroid ";
        source += DeclareOutput("position", Shader_Vector3);
    }

    // Shadow parameters
    if (props.hasRingShadows())
    {
        source += DeclareUniform("ringWidth", Shader_Float);
        source += DeclareUniform("ringRadius", Shader_Float);
        source += DeclareUniform("ringPlane", Shader_Vector4);
        source += DeclareUniform("ringCenter", Shader_Vector3);
        source += DeclareUniform("ringScale", Shader_Vector3);
        source += DeclareOutput("ringShadowTexCoord", Shader_Vector4);
    }

    if (props.hasCloudShadows())
    {
        source += DeclareUniform("cloudShadowTexOffset", Shader_Float);
        source += DeclareUniform("cloudHeight", Shader_Float);
        for (unsigned int i = 0; i < props.nLights; i++)
        {
            if (props.hasCloudShadowForLight(i))
                source += DeclareOutput(CloudShadowTexCoord(i), Shader_Vector2);
        }
    }

    const bool localMesh = props.hasLocalShadowMap() && !util::is_set(props.texUsage, TexUsage::MeshOnlyShadowMap);
    if (props.hasShadowMap() && !localMesh)
        source += DeclareUniform("ShadowMatrix0", Shader_Matrix4);

    if (util::is_set(props.texUsage, TexUsage::LineAsTriangles))
        source += LineDeclaration();

    source += VPFunction(props.fishEyeOverride != FisheyeOverrideMode::Disabled && fisheyeEnabled);

    if (terrain)
    {
        source += celestia::engine::TerrainSample;
        if (props.hasSelfShadows())
            source += "    clearance = terrainLight(uv, texel, in_Normal, in_Tangent, c, h, light_direction[0]);\n";
        if (props.derivesTerrainNormals())
        {
            // Authored normals replace the slope, except for shadow-map bias.
            if (util::is_set(props.texUsage, TexUsage::RegionNormal) && !props.hasShadowMap())
                source += "if (regionLoaded.y == 0.0)\n";
            source += celestia::engine::TerrainNormal;
        }
        source += celestia::engine::TerrainVertex;
    }

    // Begin main() function
    source += "\nvoid main(void)\n{\n";
    if (props.animatedMesh)
        source += AnimatedVertex;
    if (terrain)
    {
        source += celestia::engine::TerrainInputs;
        if (props.regionalSlopes)
            source += celestia::engine::RegionSlopeWeight;
        for (unsigned i = 0; i < RegionMaps.size(); ++i)
            if (util::is_set(props.texUsage, RegionMaps[i]))
                source += fmt::format("regionUV{0} = regionTransform{0}.xy + uv * regionTransform{0}.zw;\n", i);
        if (props.hasSelfShadows())
            source += R"glsl(
    // Only odd vertices can move relative to the parent triangle.
    float odd = float((grid.x | grid.y) & 1);
    terrainClearance = vec4(vertex.clearance, vertex.parentClearance, vertex.weight, odd);
)glsl";
    }
    if (props.lightModel != LightingModel::ParticleDiffuseModel)
        source += "normal = in_Normal;\n";

    if (needsNormalizedPosition(props) || props.hasRingShadows())
        source += "position = in_Position.xyz;\n";

    if (props.usesTangentSpaceLighting())
        source += "tangent = in_Tangent;\n";
    if (props.lightModel == LightingModel::GltfModel)
    {
        source += celestia::engine::gltf::Vertex;
        if (props.animatedMesh)
            source += "vec3 nodeTangent = mat3(nodeTransform) * in_Tangent.xyz;\n"
                      "gltfTangent = vec4(dot(nodeTangent, nodeTangent) > 0.0 ? normalize(nodeTangent) : vec3(0.0), "
                      "in_Tangent.w * sign(determinant(nodeNormalMatrix)));\n";
    }

    if (props.lightModel == LightingModel::UnlitModel && util::is_set(props.texUsage, TexUsage::VertexColors))
        source += "diff = in_Color;\n";

    if (props.hasShadowMap())
    {
        source += "cosNormalLightDir = dot(in_Normal, " + LightProperty(0, "direction") + ");\n";
        // Interpolate mesh receivers in object space. Interpolating the three
        // light-space components independently can move thin triangles off
        // their own shadow plane. Transform derivatives without translation.
        if (localMesh)
        {
            source += "shadowTexCoord0 = vec4(in_Position.xyz, 1.0);\n";
        }
        else
        {
            source += terrain && props.hasLocalShadowMap() ? "shadowTexCoord0 = ShadowMatrix0 * vec4(terrainOffset, 1.0);\n" :
                                "shadowTexCoord0 = ShadowMatrix0 * vec4(in_Position.xyz, 1.0);\n";
            if (props.hasLocalShadowMap())
                source += "shadowTexCoord0.xyz -= vec3(0.5);\n";
        }
    }

    unsigned int nTexCoords = 0;

    // Output the texture coordinates. Use just a single texture coordinate if all textures are mapped
    // identically. The texture offset is added for cloud maps; specular and night texture are not offset
    // because cloud layers never have these textures.
    if (props.hasTextureCoordTransform())
    {
        if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        {
            source += "diffTexCoord = " + TexCoord2D(nTexCoords, true) + " + vec2(texCoordOffset, 0.0);\n";
            ++nTexCoords;
        }

        if (util::is_set(props.texUsage, TexUsage::NormalTexture))
        {
            source += "normTexCoord = " + TexCoord2D(nTexCoords, true) + " + vec2(texCoordOffset, 0.0);\n";
            ++nTexCoords;
        }

        if (util::is_set(props.texUsage, TexUsage::SpecularTexture))
        {
            source += "specTexCoord = " + TexCoord2D(nTexCoords, true) + ";\n";
            ++nTexCoords;
        }

        if (util::is_set(props.texUsage, TexUsage::NightTexture))
        {
            source += "nightTexCoord = " + TexCoord2D(nTexCoords, true) + ";\n";
            ++nTexCoords;
        }

        if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
        {
            source += "emissiveTexCoord = " + TexCoord2D(nTexCoords, true) + ";\n";
            ++nTexCoords;
        }

        if (util::is_set(props.texUsage, TexUsage::OverlayTexture))
        {
            source += "overlayTexCoord = " + TexCoord2D(nTexCoords, true) + ";\n";
            nTexCoords++;
        }
        if (util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture))
        {
            source += fmt::format("groundTexCoord = vec3({}, sign(texCoordTransform[{}].z));\n",
                                  TexCoord2D(nTexCoords, true), nTexCoords);
            ++nTexCoords;
        }
    }
    else if (util::is_set(props.texUsage, TransformableTexturesMask))
    {
        source += "diffTexCoord = " + TexCoord2D(0, false) + ";\n";
        source += "diffTexCoord.x += texCoordOffset;\n";
    }

    // Ring texture coordinates are smooth across the ring plane. The fragment
    // shader separately rejects intersections that point away from the light.
    if (props.hasRingShadows())
    {
        source += "vec3 ringShadowPosition = in_Position.xyz * ringScale;\n";
        source += "vec3 ringShadowProjection;\n";
        source += "float ringPlaneDistance = -(dot(ringShadowPosition, ringPlane.xyz) + ringPlane.w);\n";
        source += "float ringShadowDistance;\n";
        for (unsigned int j = 0; j < props.nLights; j++)
        {
            if (props.hasRingShadowForLight(j))
            {
                source += "ringShadowDistance = ringPlaneDistance / dot(" +
                  LightProperty(j, "direction") + ", ringPlane.xyz);\n";
                source += "ringShadowProjection = ringShadowPosition + " +
                  LightProperty(j, "direction") + " * ringShadowDistance;\n";
                source += RingShadowTexCoord(j) +
                  " = (length(ringShadowProjection - ringCenter) - ringRadius) * ringWidth;\n";
            }
        }
    }

    if (props.hasCloudShadows())
    {
        // Map the cloud shadows with the cloud texture's own coordinates. The
        // sphere mesh passes the cloud texture after the surface textures, so
        // its transform comes after theirs. Do not use diffTexCoord: it is not
        // declared when the planet has no base texture.
        std::string cloudTexCoord = props.hasTextureCoordTransform()
            ? TexCoord2D(nTexCoords, true)
            : TexCoord2D(0, false);

        for (unsigned int j = 0; j < props.nLights; j++)
        {
            if (props.hasCloudShadowForLight(j))
            {
                source += "{\n";

                // A cheap way to calculate cloud shadow texture coordinates that doesn't correctly account
                // for sun angle.
                source += "    " + CloudShadowTexCoord(j) + " = " + cloudTexCoord + " + vec2(cloudShadowTexOffset, 0.0);\n";

                // Disabled: there are too many problems with this approach,
                // though it should theoretically work. The inverse trig
                // approximations produced by the shader compiler are crude
                // enough that visual anomalies are apparent. And in the current
                // GeForce 8800 driver, this shader produces an internal compiler
                // error. Cloud shadows are trivial if the cloud texture is a cube
                // map. Also, DX10 capable hardware could efficiently perform
                // the rect-to-spherical conversion in the pixel shader with an
                // fp32 texture serving as a lookup table.
#if 0
                // Compute the intersection of the sun direction and the cloud layer (currently assumed to be a sphere)
                source += "    float rq = dot(" + LightProperty(j, "direction") + ", in_Position.xyz);\n";
                source += "    float qq = dot(in_Position.xyz, in_Position.xyz) - cloudHeight * cloudHeight;\n";
                source += "    float d = sqrt(max(rq * rq - qq, 0.0));\n";
                source += "    vec3 cloudSpherePos = (in_Position.xyz + (-rq + d) * " + LightProperty(j, "direction") + ");\n";
                //source += "    vec3 cloudSpherePos = in_Position.xyz;\n";

                // Find the texture coordinates at this point on the sphere by converting from rectangular to spherical; this is an
                // expensive calculation to perform per vertex.
                source += "    float invPi = 1.0 / 3.1415927;\n";
                source += "    " + CloudShadowTexCoord(j) + ".y = 0.5 - asin(cloudSpherePos.y) * invPi;\n";
                source += "    float u = fract(atan(cloudSpherePos.x, cloudSpherePos.z) * (invPi * 0.5) + 0.75);\n";
                source += "    if (diffTexCoord.x < 0.25 && u > 0.5) u -= 1.0;\n";
                source += "    else if (diffTexCoord.x > 0.75 && u < 0.5) u += 1.0;\n";
                source += "    " + CloudShadowTexCoord(j) + ".x = u + cloudShadowTexOffset;\n";
#endif

                source += "}\n";
            }
        }
    }

    if (util::is_set(props.texUsage, TexUsage::PointSprite))
        source += PointSizeCalculation();
    else if (util::is_set(props.texUsage, TexUsage::StaticPointSize))
        source += StaticPointSize();

    source += terrain ? celestia::engine::TerrainProjection : VertexPosition(props);
    source += "}\n";

    DumpVSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto vs = GLVertexShader::create(source, status); status == GLShaderStatus::OK)
        return vs;

    return GLVertexShader{};
}


GLFragmentShader
buildFragmentShader(const ShaderProperties& props)
{
    const bool emitLineAA = util::is_set(props.texUsage, TexUsage::LineAsTriangles);

    std::string source(surfaceShaderVersion(props));
    source += CommonHeader;
    if (props.applyCameraExposure)
        source += CameraExposureDefine;
    source += FragmentHeader;
    if (props.effects == LightingEffects::SurfacePsf)
        source += DeclareUniform("meshWeights", Shader_Vector2);
    if (props.effects == LightingEffects::CalibratedEmission)
        source += DeclareUniform("emissiveScale", Shader_Float);
    if (props.effects == LightingEffects::SurfaceEmission)
    {
        source += DeclareUniform("nightEmissiveScale", Shader_Float);
        source += DeclareUniform("materialEmissiveScale", Shader_Float);
        source += DeclareUniform("materialEmission", Shader_Vector3);
    }
    std::string diffTexCoord("diffTexCoord");
    std::string specTexCoord;
    std::string nightTexCoord;
    std::string normTexCoord;
    std::string emissiveTexCoord;
    std::string overlayTexCoord;
    if (props.hasTextureCoordTransform())
    {
        specTexCoord = "specTexCoord";
        nightTexCoord = "nightTexCoord";
        emissiveTexCoord = "emissiveTexCoord";
        normTexCoord = "normTexCoord";
        overlayTexCoord = "overlayTexCoord";
    }
    else
    {
        specTexCoord     = diffTexCoord;
        nightTexCoord    = diffTexCoord;
        normTexCoord     = diffTexCoord;
        emissiveTexCoord = diffTexCoord;
        overlayTexCoord  = diffTexCoord;
    }

    source += TextureSamplerDeclarations(props);
    source += TextureCoordDeclarations(props, Shader_In);
    if (props.hasSelfShadows())
    {
        source += celestia::engine::TerrainShadowWidth;
        source += DeclareInput("terrainClearance", Shader_Vector4);
    }

    if (props.hasScattering())
        source += ScatteringConstantDeclarations(props);

    source += DeclareUniform("eyePosition", Shader_Vector3);

    if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
        source += DeclareUniform("lunarLambert", Shader_Float);

    if (props.effects == LightingEffects::CloudLighting)
        source += DeclareUniform("cloudHorizon", Shader_Float);

    if (props.lightModel != LightingModel::ParticleDiffuseModel)
        source += "centroid " + DeclareInput("normal", Shader_Vector3);

    if (needsNormalizedPosition(props) || props.hasRingShadows())
    {
        if (props.hasScattering())
            source += "centroid ";
        source += DeclareInput("position", Shader_Vector3);
    }

    if (props.lightModel != LightingModel::UnlitModel)
    {
        source += DeclareUniform("ambientColor", Shader_Vector3);
        source += DeclareUniform("opacity", Shader_Float);
    }
    else
    {
        if (util::is_set(props.texUsage, TexUsage::VertexColors))
            source += DeclareInput("diff", Shader_Vector4);
    }

    // Declare lighting parameters
    if (props.usesTangentSpaceLighting())
        source += DeclareInput("tangent", Shader_Vector3);

    if (props.hasSpecular())
        source += DeclareUniform("shininess", Shader_Float);

    source += DeclareEclipseShadows(props);

    if (props.hasRingShadows())
    {
        source += DeclareUniform("ringTex", Shader_Sampler2D);
        source += DeclareUniform("ringPlane", Shader_Vector4);
        source += DeclareUniform("ringCenter", Shader_Vector3);
        source += DeclareUniform("ringRadius", Shader_Float);
        source += DeclareUniform("ringWidth", Shader_Float);
        source += DeclareUniform("ringScale", Shader_Vector3);
        source += DeclareInput("ringShadowTexCoord", Shader_Vector4);
        for (unsigned int i = 0; i < props.nLights; i++)
        {
            if (props.hasRingShadowForLight(i))
                source += DeclareUniform(IndexedParameter("ringShadowLOD", i), Shader_Float);
        }
    }

    if (props.hasCloudShadows())
    {
        source += DeclareUniform("cloudShadowTex", Shader_Sampler2D);
        for (unsigned int i = 0; i < props.nLights; i++)
            source += DeclareInput(CloudShadowTexCoord(i), Shader_Vector2);
    }

    if (props.usePointSize())
        source += DeclareInput("pointFade", Shader_Float);

    if (emitLineAA)
        source += LineFragmentDeclaration();

    if (props.hasShadowMap())
    {
        source += DeclareUniform("shadowMapSize", Shader_Float);
        source += CalculateShadow(props);
    }

    source += DeclareLights(props);

    const bool gltf = props.lightModel == LightingModel::GltfModel;
    if (gltf)
        source += celestia::engine::gltf::FragmentDeclarations;

    source += "\nvoid main(void)\n{\n";
    source += "vec4 color;\n";

    // Derivatives are undefined after an alpha-mask discard.
    if (props.hasLocalShadowMap() && !util::is_set(props.texUsage, TexUsage::MeshOnlyShadowMap))
        source += "shadowDx = dFdx(shadowTexCoord0.xyz);\nshadowDy = dFdy(shadowTexCoord0.xyz);\n";

    if (gltf && props.animatedMesh)
        source += "vec3 faceNormal = cross(dFdx(position), dFdy(position));\n"
                  "vec3 N = normalize(dot(normal, normal) > 0.0 ? normal : (gl_FrontFacing ? faceNormal : -faceNormal));\n";
    else if (props.lightModel != LightingModel::ParticleDiffuseModel)
        source += "vec3 N = normalize(normal);\n";

    if (usesDisplacedAtmosphere(props))
    {
        source += util::is_set(props.texUsage, TexUsage::MeshScattering)
            ? "vec3 atmospherePosition = position / modelUnitsPerRadius;\n"
            : "vec3 atmospherePosition = position;\n";
        source += "vec3 nposition = normalize(atmospherePosition);\n";
    }
    else if (needsNormalizedPosition(props))
        source += "vec3 nposition = normalize(position);\n";

    if (util::is_set(props.texUsage, TexUsage::RegionNormal))
    {
        // Like body maps, only slopes derived from elevations receive ground bounce.
        source += celestia::engine::RegionNormal;
        if (props.regionalSlopes)
            source += "float derived = slopeCoverage;\n";
        if (!props.usesTangentSpaceLighting())
        {
            source += "vec3 slope = N;\n";
            source += celestia::engine::RegionNormalBlend;
            source += "float slopeWeight = 1.0 - authored;\n";
        }
        else if (props.derivesTerrainNormals())
        {
            source += "vec3 slope = N;\nN = nposition;\nfloat slopeWeight = derived;\n";
        }
    }

    if (props.lightModel != LightingModel::UnlitModel)
        source += "vec4 diff = vec4(ambientColor, opacity);\n";
    else if (!util::is_set(props.texUsage, TexUsage::VertexColors))
        source += "vec4 diff = vec4(1.0);\n";

    if (props.usesTangentSpaceLighting())
    {
        source += "vec3 T = normalize(tangent);\n";
        if (props.isViewDependent())
            source += DeclareLocal("eyeDir_tan", Shader_Vector3); // tangent space eye vector
        for (unsigned int i = 0; i < props.nLights; i++)
            source += DeclareLocal(LightDir_tan(i), Shader_Vector3);
    }

    if (props.hasSpecular())
        source += "vec4 spec = vec4(0.0);\n";

    bool useSeparateDiffuse = !props.usesTangentSpaceLighting() &&
                              (props.hasSpecular() ||
                               props.usesShadows() ||
                               props.isViewDependent() ||
                               props.hasScattering());

    if (useSeparateDiffuse)
        source += DeclareLocal("diffFactors", Shader_Vector4);

    if (util::is_set(props.texUsage, TexUsage::NightTexture))
        source += "float totalLight = 0.0;\n";

    if (gltf)
    {
        source += celestia::engine::gltf::Surface;
        if (props.effects == LightingEffects::CalibratedEmission)
            source += "diff.rgb = base.rgb + emission;\n";
    }

    if (usesDisplacedAtmosphere(props))
        source += "vec3 eyeDir = normalize(eyePosition - atmospherePosition);\n";
    else if (gltf)
        source += "vec3 eyeDir = normalize(eyePosition - position);\n";
    else if (props.isViewDependent() || props.hasScattering())
        source += "vec3 eyeDir = normalize(eyePosition - nposition);\n";

    if (props.usesTangentSpaceLighting())
    {
        source += "vec3 bitangent = cross(N, T);\n";
        if (props.isViewDependent())
            source += TangentSpaceTransform("eyeDir_tan", "eyeDir");
    }
    else if (props.isViewDependent() || props.hasScattering())
    {
        source += "float NV = dot(N, eyeDir);\n";
    }

    if (props.lightModel != LightingModel::UnlitModel)
    {
        source += DeclareLocal("NL", Shader_Float);
        if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
        {
            source += DeclareLocal("cosPhaseAngle", Shader_Float);
            source += DeclareLocal("phaseAngle", Shader_Float);
            source += DeclareLocal("lunarLimbDarkening", Shader_Float);
            source += DeclareLocal("lunarWeight", Shader_Float);
        }
        for (unsigned int i = 0; i < props.nLights; i++)
            source += AddDirectionalLightContrib(i, props);
    }

    if (props.usesShadows())
        source += "vec3 shadow;\n";

    // Sum the illumination from each light source, computing a total diffuse and specular
    // contributions from all sources.
    if (gltf)
    {
        for (unsigned i = 0; i < props.nLights; ++i)
        {
            bool shadows = props.hasShadowsForLight(i);
            if (shadows)
                source += ShadowsForLightSource(props, i);
            std::string weight = shadows ? "shadow" : SeparateDiffuse(i);
            if (props.hasShadowMap() && !props.hasLocalShadowMap() && i == 0)
                weight += " * calculateShadow(gl_FrontFacing ? cosNormalLightDir : -cosNormalLightDir)";
            source += "diff.rgb += " + weight + " * " + SurfaceLight(i, "diffuse", props)
                    + " * gltfBRDF(N, eyeDir, " + LightProperty(i, "direction") + ", base.rgb, mr.x, mr.y);\n";
        }
    }
    else if (props.usesTangentSpaceLighting())
    {
        const bool regionNormal = util::is_set(props.texUsage, TexUsage::RegionNormal);
        if (regionNormal)
            source += "vec3 n = regional;\nif (authored == 0.0) {\n";
        else
            source += "vec3 n;\n";
        if (util::is_set(props.texUsage, TexUsage::CompressedNormalTexture))
        {
            source += "n.xy = texture(normTex, " + normTexCoord + ".st).ag * 2.0 - vec2(1.0);\n";
            source += regionNormal
                ? "n.z = sqrt(max(0.0, 1.0 - n.x * n.x - n.y * n.y));\n"
                : "n.z = sqrt(1.0 - n.x * n.x - n.y * n.y);\n";
        }
        else
        {
            source += "n = texture(normTex, " + normTexCoord + ".st).xyz * 2.0 - vec3(1.0);\n";
        }

        // Match body maps outside the regions. Slopes derived from elevations are lit without a body map's terminator fade.
        if (props.regionalSlopes)
            source += "n = n * (1.0 - derived) + "
                      "derived * vec3(dot(T, slope), dot(-bitangent, slope), dot(N, slope));\n";
        if (regionNormal)
            source += "}\n";

        source += "float l;\n";

        if (props.isViewDependent())
        {
            source += "vec3 V = normalize(eyeDir_tan);\n";

            if (props.hasSpecular())
            {
                source += "vec3 H;\n";
                source += "float NH;\n";
            }
            if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
                source += "float NV = dot(n, V);\n";
        }

        for (unsigned i = 0; i < props.nLights; i++)
        {
            // Bump mapping with self shadowing
            source += "NL = dot(" + LightDir_tan(i) + ", n);\n";
            std::string facing = "clamp(" + LightDir_tan(i) + ".z * 8.0, 0.0, 1.0)";
            if (props.regionalSlopes)
                facing = "mix(" + facing + ", 1.0, derived)";
            if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
            {
                source += "NL = max(0.0, NL);\n";
                source += "cosPhaseAngle = dot(eyeDir_tan, " + LightDir_tan(i) + ");\n";
                source += LunarLambert();
                source += "l = mix(NL, 2.0 * NL / (max(NV, 0.001) + NL), lunarWeight) * " + facing + ";\n";
            }
            else
            {
                source += "l = max(0.0, dot(" + LightDir_tan(i) + ", n)) * " + facing + ";\n";
            }
            if (props.effects == LightingEffects::CloudLighting)
                source += "l = max(l, " + IndexedParameter("cloudTwilight", i) + ");\n";

            if (util::is_set(props.texUsage, TexUsage::NightTexture))
                source += "totalLight += l * " + LightProperty(i, "brightness") + ";\n";

            if (props.hasShadowsForLight(i))
                source += ShadowsForLightSource(props, i);

            std::string illum(props.hasShadowsForLight(i) ? "l * shadow" : "l");
            source += "diff.rgb += " + illum + " * " + SurfaceLight(i, "diffuse", props) + ";\n";

            if (props.hasSpecular())
            {
                source += "H = normalize(eyeDir_tan + " + LightDir_tan(i) + ");\n";
                source += "NH = max(0.0, dot(n, H));\n";
                source += "spec.rgb += " + illum + " * pow(NH, shininess) * " + SurfaceLight(i, "specular", props) + ";\n";
            }
        }
    }
    else if (props.hasSpecular())
    {
        source += "float NH;\n";
        if (!props.hasLocalShadowMap())
            source += "float shadowMapCoeff = 1.0;\n";

        // Sum the contributions from each light source
        for (unsigned i = 0; i < props.nLights; i++)
        {
            if (props.hasShadowsForLight(i))
                source += ShadowsForLightSource(props, i);

            std::string illum(props.hasShadowsForLight(i) ? "shadow" : SeparateDiffuse(i));
            source += "diff.rgb += " + illum + " * " + SurfaceLight(i, "diffuse", props) + ";\n";
            source += "NH = max(0.0, dot(N, normalize(" + LightProperty(i, "halfVector") + ")));\n";
            source += "spec.rgb += " + illum + " * pow(NH, shininess) * " + SurfaceLight(i, "specular", props) + ";\n";
            if (props.hasShadowMap() && !props.hasLocalShadowMap() && i == 0)
                source += ApplyShadow(true);
        }
    }
    else if (props.usesShadows())
    {
        if (!props.hasLocalShadowMap())
            source += "float shadowMapCoeff = 1.0;\n";
        // Sum the contributions from each light source
        for (unsigned i = 0; i < props.nLights; i++)
        {
            source += ShadowsForLightSource(props, i);
            source += "diff.rgb += shadow * " + SurfaceLight(i, "diffuse", props) + ";\n";
            if (props.hasShadowMap() && !props.hasLocalShadowMap() && i == 0)
                source += ApplyShadow(false);
        }
    }

    // Mesh shadow maps occlude direct light, not the diffuse sky.
    if (usesIndirectLight(props) && props.effects != LightingEffects::CloudLighting &&
        props.lightModel != LightingModel::UnlitModel && props.nLights > 0)
    {
        if (usesPlanetshine(props))
            source += "skyLight += reflectedSky;\n";
        if (gltf && props.multipleScattering)
            source += "skyLight *= indirectColor;\n";
        source += "diff.rgb += skyLight;\n";
    }

    const bool regionSurface = util::is_set(props.texUsage, TexUsage::RegionSurface);
    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
    {
        if (props.usePointSize())
            source += "color = texture(diffTex, gl_PointCoord);\n";
        else
            source += "color = texture(diffTex, " + diffTexCoord + ".st);\n";
    }
    else
    {
        source += regionSurface ? "color = vec4(uncoveredColor, 1.0);\n" : "color = vec4(1.0);\n";
    }

#if POINT_FADE
    if (props.usePointSize())
    {
        source += "color.a *= pointFade;\n";
    }
#endif

    if (regionSurface)
        source += "if (regionLoaded.x > 0.0) color.rgb = texture(regionTex0, regionUV0).rgb;\n";

    // Mix in the overlay color with the base color
    if (util::is_set(props.texUsage, TexUsage::OverlayTexture))
    {
        source += "vec4 overlayColor = texture(overlayTex, " + overlayTexCoord + ".st);\n";
        if (regionSurface && !util::is_set(props.texUsage, TexUsage::DiffuseTexture))
            source += "overlayColor.rgb *= uncoveredColor;\n";
        source += "color.rgb = mix(color.rgb, overlayColor.rgb, overlayColor.a);\n";
    }

    if (props.hasSpecular())
    {
        // Add in the specular color
        if (util::is_set(props.texUsage, TexUsage::SpecularInDiffuseAlpha))
            source += "fragColor = vec4(color.rgb, 1.0) * diff + float(color.a) * spec;\n";
        else if (util::is_set(props.texUsage, TexUsage::SpecularTexture))
            source += "fragColor = color * diff + texture(specTex, " + specTexCoord + ".st) * spec;\n";
        else
            source += "fragColor = color * diff + spec;\n";
    }
    else
    {
        source += "fragColor = color * diff;\n";
    }

    if (util::is_set(props.texUsage, TexUsage::NightTexture))
    {
        if (useSeparateDiffuse && props.nLights > 0)
        {
            for (int k = 0; k < props.nLights - 1; k++)
                source += SeparateDiffuse(k) + " + ";
            source += SeparateDiffuse(props.nLights - 1) + ";\n";
        }

        source += NightTextureBlend();
        if (props.effects == LightingEffects::SurfaceEmission)
            source += "fragColor.rgb += texture(nightTex, " + nightTexCoord + ".st).rgb * (totalLight * nightEmissiveScale);\n";
        else
            source += "fragColor += texture(nightTex, " + nightTexCoord + ".st) * totalLight;\n";
    }

    if (props.effects == LightingEffects::SurfaceEmission)
        source += "fragColor.rgb += materialEmission;\n";

    if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
    {
        if (props.effects == LightingEffects::SurfaceEmission)
            source += "fragColor.rgb += texture(emissiveTex, " + emissiveTexCoord + ".st).rgb * materialEmissiveScale;\n";
        else
            source += "fragColor += texture(emissiveTex, " + emissiveTexCoord + ".st);\n";
    }

    // Include the effect of atmospheric scattering.
    if (props.hasScattering())
    {
        bool cloud = props.effects == LightingEffects::CloudLighting && usesAtmosphericLighting(props);
        bool displaced = usesDisplacedAtmosphere(props);
        if (cloud)
            source += "if (atmosphereRadius.x > 1.0 || dot(eyePosition, eyePosition) < 1.0) {\n";
        else if (displaced)
            // For geometry beyond the far boundary the depth-tested shell owns the full ray.
            source += "if (hasAtmosphereShell == 0 || dot(atmospherePosition, atmospherePosition) <= atmosphereRadius.y) {\n";
        source += AtmosphericEffects(props);
        source += "fragColor.rgb = fragColor.rgb * scatterEx + scatterColor;\n";
        if (cloud || displaced)
            source += "}\n";
    }

    // Limb darkening
    if (props.lightModel == LightingModel::StarModel)
    {
        source += "fragColor.rgb = fragColor.rgb * (1.0 - vec3(1.0 - NV) * vec3(0.56, 0.61, 0.72));\n";
    }

    if (emitLineAA)
    {
        // Analytical edge anti-aliasing. Geometry is inflated 1px past the
        // visible edge (lineEdge < 1.0). Feather is 1px wide centered on the
        // visible edge — fwidth(lineU) is ~2/inflatedPx, so 0.5*fwidth gives
        // a half-pixel half-width.
        source += "float lineHalfPx = fwidth(lineU) * 0.5;\n";
        source += "fragColor.a *= 1.0 - smoothstep(lineEdge - lineHalfPx, lineEdge + lineHalfPx, abs(lineU));\n";
    }

    if (props.effects == LightingEffects::CalibratedEmission)
        source += "fragColor.rgb *= emissiveScale;\n";
    if (props.effects == LightingEffects::SurfacePsf)
    {
        source += R"glsl(
    vec3 ambient = color.rgb * ambientColor;
    writeMeterColor(vec4(mix(ambient, fragColor.rgb, meshWeights.y) * cameraExposure, fragColor.a));
    fragColor.rgb = mix(ambient, fragColor.rgb, meshWeights.x) * cameraExposure;
)glsl"sv;
    }
    else
    {
        source += CameraExposureOutput;
    }
    source += "}\n";

    DumpFSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto fs = GLFragmentShader::create(source, status); status == GLShaderStatus::OK)
        return fs;

    return GLFragmentShader{};
}

GLVertexShader
buildRingsVertexShader(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string source(VersionHeader);
    source += CommonHeader;
    source += VertexHeader;
    source += CommonAttribs;

    source += DeclareUniform("ringWidth", Shader_Float);
    source += DeclareUniform("ringRadius", Shader_Float);

    const bool screenRing = util::is_set(props.texUsage, TexUsage::ScreenRing);
    if (screenRing)
        source += DeclareUniform("ringPass", Shader_Float);
    source += DeclareLights(props);

    source += DeclareOutput("position", Shader_Vector3);
    if (props.hasEclipseShadows())
    {
        source += DeclareOutput("shadowDepths", Shader_Vector4);
    }

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += DeclareOutput("diffTexCoord", Shader_Vector2);

    source += VPFunction(props.fishEyeOverride != FisheyeOverrideMode::Disabled && fisheyeEnabled);

    source += "\nvoid main(void)\n{\n";

    if (screenRing)
        source += "if (ringPass > 0.5) { gl_Position = vec4(in_Position.xyz, 1.0); return; }\n";

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += "diffTexCoord = " + TexCoord2D(0, false) + ";\n";

    source += "position = in_Position.xyz * (ringRadius + ringWidth * in_TexCoord0.s);\n";
    if (props.hasEclipseShadows())
    {
        for (unsigned int i = 0; i < props.nLights; i++)
        {
            source += ShadowDepth(i) + " = dot(position, " +
                       LightProperty(i, "direction") + ");\n";
        }
    }

    source += "set_vp(vec4(position.xyz, 1.0));\n";
    if (screenRing)
        source += "gl_Position.z = 0.0;\n";
    source += "}\n";

    DumpVSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto vs = GLVertexShader::create(source, status); status == GLShaderStatus::OK)
        return vs;

    return GLVertexShader{};
}


GLFragmentShader
buildRingsFragmentShader(const ShaderProperties& props)
{
    std::string source(VersionHeader);
    source += CommonHeader;
    if (props.applyCameraExposure)
        source += CameraExposureDefine;
    source += FragmentHeader;

    source += DeclareUniform("ambientColor", Shader_Vector3);
    source += DeclareUniform("ringHalf", Shader_Float);
    source += DeclareUniform("ringAtmosphereRadius", Shader_Float);
    const bool screenRing = util::is_set(props.texUsage, TexUsage::ScreenRing);
    if (screenRing)
        source += "uniform float ringPass, ringRadius, ringWidth;\nuniform mat3 ringFromPixel;\n";
    if (util::is_set(props.texUsage, TexUsage::ClipFarPlane))
        source += DeclareUniform("ringFarClipPlane", Shader_Vector4);

    source += DeclareLights(props);

    source += DeclareUniform("eyePosition", Shader_Vector3);
    if (!screenRing)
        source += DeclareInput("position", Shader_Vector3);

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
    {
        if (!screenRing)
            source += DeclareInput("diffTexCoord", Shader_Vector2);
        source += DeclareUniform("diffTex", Shader_Sampler2D);
    }

    if (props.hasEclipseShadows())
    {
        if (!screenRing)
            source += DeclareInput("shadowDepths", Shader_Vector4);

        for (unsigned int i = 0; i < props.nLights; i++)
        {
            for (unsigned int j = 0; j < props.getEclipseShadowCountForLight(i); j++)
            {
                source += DeclareUniform(IndexedParameter("shadowTexGenS", i, j), Shader_Vector4);
                source += DeclareUniform(IndexedParameter("shadowTexGenT", i, j), Shader_Vector4);
                source += DeclareUniform(IndexedParameter("shadowFalloff", i, j), Shader_Float);
                source += DeclareUniform(IndexedParameter("shadowMaxDepth", i, j), Shader_Float);
            }
        }
    }

    source += "\nvoid main(void)\n{\n";

    // When splitting the ring around the atmosphere, drop the half that belongs
    // to the other side. A fragment is behind the atmosphere when the eye->
    // fragment ray crosses the shell, i.e. a ray-sphere root lies in (0, 1).
    // The eye and ring are always outside the shell here (the split only runs
    // outside the rings, which dwarf the atmosphere), so the test needs no sqrt
    // or divide: b < 0 and a + b > 0 place the near root in (0, 1), b*b >= a*c
    // makes the roots real. The drop uses alpha 0, not discard, so every lane
    // stays alive and texture derivatives match an unsplit draw (no mip seam).
    if (screenRing)
    {
        source += "if (ringPass < 0.5) { fragColor = vec4(0.0); return; }\n"
                  "vec3 h = ringFromPixel * vec3(floor(gl_FragCoord.xy) + 0.5, 1.0);\n"
                  // A covered sample can be in front of the horizon while its pixel center is not.
                  "if (h.z <= 0.0) h += 0.5 * (sign(ringFromPixel[0].z) * ringFromPixel[0] + "
                  "sign(ringFromPixel[1].z) * ringFromPixel[1]);\n"
                  "vec2 xy = h.xy / (h.z != 0.0 ? h.z : 1.0);\nvec3 position = vec3(xy.x, 0.0, xy.y);\n";
        if (props.hasEclipseShadows())
        {
            source += "vec4 shadowDepths = vec4(0.0);\n";
            for (unsigned i = 0; i < props.nLights; ++i)
                source += ShadowDepth(i) + " = dot(position, " + LightProperty(i, "direction") + ");\n";
        }
    }
    source += "bool dropFragment = false;\n"
              "if (ringHalf != 0.0)\n{\n"
              "    vec3 ringDir = position - eyePosition;\n"
              "    float a = dot(ringDir, ringDir);\n"
              "    float b = dot(eyePosition, ringDir);\n"
              "    float c = dot(eyePosition, eyePosition) - ringAtmosphereRadius * ringAtmosphereRadius;\n"
              "    bool behind = b < 0.0 && a + b > 0.0 && b * b >= a * c;\n"
              "    dropFragment = (ringHalf > 0.0 && behind) || (ringHalf < 0.0 && !behind);\n"
              "}\n"
              "vec4 diff = vec4(ambientColor, 1.0);\n";

    // Get the normalized direction from the eye to the vertex
    source += "vec3 eyeDir = normalize(eyePosition - position);\n";

    source += DeclareLocal("color", Shader_Vector4);
    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += screenRing ? "color = texture(diffTex, vec2((length(xy)-ringRadius)/ringWidth, 0.0));\n"
                             : "color = texture(diffTex, diffTexCoord.st);\n";
    else
        source += "color = vec4(1.0);\n";
    source += DeclareLocal("opticalDepth", Shader_Float, "color.a");
    if (props.hasEclipseShadows())
        source += DeclareLocal("shadow", Shader_Float);

    // Sum the contributions from each light source
    source += DeclareLocal("intensity", Shader_Float);
    source += DeclareLocal("litSide", Shader_Float);

    for (unsigned i = 0; i < props.nLights; i++)
    {
        // litSide is 1 when viewer and light are on the same side of the rings, 0 otherwise
        source += "litSide = 1.0 - step(0.0, " + LightProperty(i, "direction") + ".y * eyeDir.y);\n";
        //source += assign("litSide", 1.0f - step(0.0f, sh_vec3("eyePosition")["y"]));

        source += "intensity = (dot(" + LightProperty(i, "direction") + ", eyeDir) + 1.0) * 0.5;\n";
        source += "intensity = mix(intensity, intensity * (1.0 - opticalDepth), litSide);\n";
        if (props.getEclipseShadowCountForLight(i) > 0)
        {
            // Planet shadows on rings retain their linear falloff.
            source += fmt::format("shadow = 1.0 - clamp((2.0 * length({} - vec2(0.5)) - 1.0) * {}, 0.0, {});\n",
                                  ShadowCenter(i, 0, "position"sv), IndexedParameter("shadowFalloff", i, 0),
                                  IndexedParameter("shadowMaxDepth", i, 0));
            source += "shadow = min(1.0, shadow + step(0.0, " + ShadowDepth(i) + "));\n";
#if 0
            source += "diff.rgb += (shadow * " + SeparateDiffuse(i) + ") * " +
                FragLightProperty(i, "color") + ";\n";
#endif
            source += "diff.rgb += (shadow * intensity) * " + LightProperty(i, "diffuse") + ";\n";
        }
        else
        {
            source += "diff.rgb += intensity * " + LightProperty(i, "diffuse") + ";\n";
#if 0
            source += SeparateDiffuse(i) + " = (dot(" +
                LightProperty(i, "direction") + ", eyeDir) + 1.0) * 0.5;\n";
#endif
#if 0
            source += "diff.rgb += " + SeparateDiffuse(i) + " * " +
                FragLightProperty(i, "color") + ";\n";
#endif
        }
    }

    if (util::is_set(props.texUsage, TexUsage::ClipFarPlane))
    {
        // Reject after filtering to preserve texture derivatives at the clip edge.
        source += "if (dot(ringFarClipPlane, vec4(position, 1.0)) < 0.0) discard;\n";
    }
    source += "if (dropFragment) opticalDepth = 0.0;\n";
    source += "fragColor = vec4(color.rgb * diff.rgb, opticalDepth);\n";

    source += CameraExposureOutput;
    source += "}\n";

    DumpFSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto fs = GLFragmentShader::create(source, status); status == GLShaderStatus::OK)
        return fs;

    return GLFragmentShader{};
}


GLVertexShader
buildAtmosphereVertexShader(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string source(VersionHeader);
    source += "// buildAtmosphereVertexShader\n";
    source += CommonHeader;
    source += VertexHeader;
    source += CommonAttribs;

    source += DeclareLights(props);
    source += DeclareUniform("eyePosition", Shader_Vector3);
    // centroid avoids MSAA extrapolating position past the triangle at the shell
    // silhouette, which over-brightens edge samples into dashes along the limb.
    source += "centroid " + DeclareOutput("position", Shader_Vector3);

    source += VPFunction(props.fishEyeOverride != FisheyeOverrideMode::Disabled && fisheyeEnabled);

    // Begin main() function
    source += "\nvoid main(void)\n{\n";
    source += "    position = in_Position.xyz;\n";
    source += VertexPosition(props);
    source += "}\n";

    DumpVSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto vs = GLVertexShader::create(source, status); status == GLShaderStatus::OK)
        return vs;

    return GLVertexShader{};
}


GLFragmentShader
buildAtmosphereFragmentShader(const ShaderProperties& props)
{
    bool transmissionOnly =
        props.effects == LightingEffects::AtmosphereTransmission;
    bool dualSource =
        props.effects == LightingEffects::AtmosphereDualSource;

    std::string source(VersionHeader);
#ifdef GL_ES
    if (dualSource)
        source += "#extension GL_EXT_blend_func_extended : require\n";
#endif
    source += CommonHeader;
    if (dualSource)
        source += "#define DUAL_SOURCE\n";
    if (!transmissionOnly && props.applyCameraExposure)
        source += CameraExposureDefine;
    source += FragmentHeader;
    source += DeclareEclipseShadows(props);
    if (dualSource)
        source += DeclareOutput("atmosphereTransmission", Shader_Vector4);

    source += DeclareLights(props);
    source += DeclareUniform("eyePosition", Shader_Vector3);
    source += ScatteringConstantDeclarations(props);

    // Must match the centroid output in buildAtmosphereVertexShader.
    source += "centroid " + DeclareInput("position", Shader_Vector3);

    if (props.hasRingShadowForLight(0))
    {
        source += DeclareUniform("ringTex", Shader_Sampler2D);
        source += DeclareUniform("ringPlane", Shader_Vector4);
        source += DeclareUniform("ringCenter", Shader_Vector3);
        source += DeclareUniform("ringRadius", Shader_Float);
        source += DeclareUniform("ringWidth", Shader_Float);
        source += DeclareUniform("ringScale", Shader_Vector3);
        source += DeclareUniform("ringShadowLOD0", Shader_Float);
    }

    source += "\nvoid main(void)\n{\n";

    source += "vec3 nposition = normalize(position);\n";
    source += "vec3 eyeDir = normalize(eyePosition - nposition);\n";

    if (transmissionOnly)
    {
        source += DeclareLocal("scatterEx", Shader_Vector3);
        source += AtmosphericTransmission(props);
        source += "    fragColor = vec4(scatterEx, 1.0);\n";
    }
    else
    {
        source += AtmosphericEffects(props);
        source += "    fragColor = vec4(scatterColor, 0.0);\n";
        if (dualSource)
            source += "    atmosphereTransmission = vec4(scatterEx, 1.0);\n";
    }
    if (transmissionOnly)
        source += "meterColor = fragColor;\n";
    else if (dualSource)
        source += props.applyCameraExposure ? "fragColor.rgb *= cameraExposure;\n"sv : ""sv;
    else
        source += CameraExposureOutput;
    source += "}\n";

    DumpFSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto fs = GLFragmentShader::create(source, status); status == GLShaderStatus::OK)
        return fs;

    return GLFragmentShader{};
}


// The emissive shader ignores all lighting and uses the diffuse color
// as the final fragment color.
GLVertexShader
buildEmissiveVertexShader(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string source(VersionHeader);
    source += CommonHeader;
    source += VertexHeader;
    source += props.animatedMesh ? AnimatedAttribs : CommonAttribs;
    source += TextureTransformUniforms(props);

    source += DeclareUniform("opacity", Shader_Float);

    // There are no light sources used for the emissive light model, but
    // we still need the diffuse property of light 0. For other lighting
    // models, the material color is premultiplied with the light color.
    // Emissive shaders interoperate better with other shaders if they also
    // take the color from light source 0.
    source += DeclareUniformArray("light_diffuse", Shader_Vector3, 1);

    if (props.usePointSize())
        source += PointSizeDeclaration();

    source += DeclareOutput("v_Color", Shader_Vector4);
    source += DeclareOutput("v_TexCoord0", Shader_Vector2);

    source += VPFunction(props.fishEyeOverride != FisheyeOverrideMode::Disabled && fisheyeEnabled);

    // Begin main() function
    source += "\nvoid main(void)\n{\n";
    if (props.animatedMesh)
        source += AnimatedVertex;

    // Optional texture coordinates (generated automatically for point
    // sprites.)
    if ((util::is_set(props.texUsage, TexUsage::DiffuseTexture) ||
         util::is_set(props.texUsage, TexUsage::EmissiveTexture)) && !props.usePointSize())
        source += "    v_TexCoord0.st = " + TexCoord2D(0, props.hasTextureCoordTransform()) + ";\n";

    // Set the color.

    source += fmt::format("    v_Color = vec4({}, opacity);\n",
                          util::is_set(props.texUsage, TexUsage::VertexColors)
                              ? "in_Color.rgb"
                              : LightProperty(0, "diffuse"));

    // Optional point size
    if (util::is_set(props.texUsage, TexUsage::PointSprite))
        source += PointSizeCalculation();
    else if (util::is_set(props.texUsage, TexUsage::StaticPointSize))
        source += StaticPointSize();

    source += VertexPosition(props);
    source += "}\n";
    // End of main()

    DumpVSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto vs = GLVertexShader::create(source, status); status == GLShaderStatus::OK)
        return vs;

    return GLVertexShader{};
}


GLFragmentShader
buildEmissiveFragmentShader(const ShaderProperties& props)
{
    std::string source(VersionHeader);
    source += CommonHeader;
    if (props.applyCameraExposure)
        source += CameraExposureDefine;
    source += FragmentHeader;
    if (props.effects == LightingEffects::CalibratedEmission)
    {
        source += DeclareUniform("emissiveScale", Shader_Float);
        source += DeclareUniform("materialEmission", Shader_Vector3);
    }

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += DeclareUniform("diffTex", Shader_Sampler2D);
    if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
        source += DeclareUniform("emissiveTex", Shader_Sampler2D);

    if (props.usePointSize())
        source += DeclareInput("pointFade", Shader_Float);

    source += DeclareInput("v_Color", Shader_Vector4);
    source += DeclareInput("v_TexCoord0", Shader_Vector2);

    // Begin main()
    source += "\nvoid main(void)\n{\n";

    std::string colorSource = "v_Color";
    if (props.usePointSize())
    {
        source += "    vec4 color = v_Color;\n";
#if POINT_FADE
        source += "    color.a *= pointFade;\n";
#endif
        colorSource = "color";
    }

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
    {
        if (props.usePointSize())
            source += "    fragColor = " + colorSource + " * texture(diffTex, gl_PointCoord);\n";
        else
            source += "    fragColor = " + colorSource + " * texture(diffTex, v_TexCoord0.st);\n";
    }
    else
    {
        source += "    fragColor = " + colorSource + " ;\n";
    }

    if (props.effects == LightingEffects::CalibratedEmission)
    {
        source += "    fragColor.rgb += materialEmission;\n";
        if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
            source += props.usePointSize()
                ? "    fragColor.rgb += texture(emissiveTex, gl_PointCoord).rgb;\n"
                : "    fragColor.rgb += texture(emissiveTex, v_TexCoord0.st).rgb;\n";
        source += "    fragColor.rgb *= emissiveScale;\n";
    }
    source += CameraExposureOutput;
    source += "}\n";
    // End of main()

    DumpFSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto fs = GLFragmentShader::create(source, status); status == GLShaderStatus::OK)
        return fs;

    return GLFragmentShader{};
}


// Build the vertex shader used for rendering particle systems.
GLVertexShader
buildParticleVertexShader(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string source;
    source += VersionHeader;
    source += CommonHeader;
    source += VertexHeader;
    source += CommonAttribs;
    source += TextureTransformUniforms(props);

    source += "// PARTICLE SHADER\n";
    fmt::format_to(std::back_inserter(source), "// shadow count: {:x}\n", static_cast<std::uint32_t>(props.shadowCounts));

    source += DeclareLights(props);

    source += DeclareUniform("eyePosition", Shader_Vector3);

    // TODO: scattering constants

    if (props.usePointSize())
        source += PointSizeDeclaration();

     source += DeclareOutput("v_Color", Shader_Vector4);

    // Shadow parameters
    if (props.usesShadows())
        source += DeclareOutput("position", Shader_Vector3);

    source += VPFunction(props.fishEyeOverride != FisheyeOverrideMode::Disabled && fisheyeEnabled);

    // Begin main() function
    source += "\nvoid main(void)\n{\n";

#define PARTICLE_PHASE_PARAMETER 0
#if PARTICLE_PHASE_PARAMETER
    float g = -0.4f;
    float miePhaseAsymmetry = 1.55f * g - 0.55f * g * g * g;

    fmt::format_to(std::back_inserter(source), "    float mieK = {};\n", miePhaseAsymmetry);

    source += "    vec3 eyeDir = normalize(eyePosition - in_Position.xyz);\n";
    source += "    float brightness = 0.0;\n";
    for (unsigned int i = 0; i < std::min(1u, props.nLights); i++)
    {
        source += "    {\n";
        fmt::format_to(std::back_inserter(source), "         float cosTheta = dot({}, eyeDir);\n", LightProperty(i, "direction"));
        source += "         float phMie = (1.0 - mieK * mieK) / ((1.0 + mieK * cosTheta) * (1.0 + mieK * cosTheta));\n";
        source += "         brightness += phMie;\n";
        source += "    }\n";
    }
#else
    source += "    float brightness = 1.0;\n";
#endif

    // Set the color. Should *always* use vertex colors for color and opacity.
    source += "    v_Color = in_Color * brightness;\n";

    // Optional point size
    if (util::is_set(props.texUsage, TexUsage::PointSprite))
        source += PointSizeCalculation();
    else if (util::is_set(props.texUsage, TexUsage::StaticPointSize))
        source += StaticPointSize();

    source += VertexPosition(props);
    source += "}\n";
    // End of main()

    DumpVSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto vs = GLVertexShader::create(source, status); status == GLShaderStatus::OK)
        return vs;

    return GLVertexShader{};
}

GLFragmentShader
buildParticleFragmentShader(const ShaderProperties& props)
{
    std::string source;

    source += VersionHeader;
    source += CommonHeader;
    if (props.applyCameraExposure)
        source += CameraExposureDefine;
    source += FragmentHeader;

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += DeclareUniform("diffTex", Shader_Sampler2D);

    if (props.usePointSize())
        source += DeclareInput("pointFade", Shader_Float);

    if (props.usesShadows())
    {
        source += DeclareUniform("ambientColor", Shader_Vector3);
    }

    // Declare shadow parameters
    if (props.usesShadows())
    {
        source += DeclareInput("position", Shader_Vector3);
        for (unsigned int i = 0; i < props.nLights; i++)
        {
            for (unsigned int j = 0; j < props.getEclipseShadowCountForLight(i); j++)
            {
                source += DeclareUniform(IndexedParameter("shadowTexGenS", i, j), Shader_Vector4);
                source += DeclareUniform(IndexedParameter("shadowTexGenT", i, j), Shader_Vector4);
                source += DeclareUniform(IndexedParameter("shadowFalloff", i, j), Shader_Float);
                source += DeclareUniform(IndexedParameter("shadowMaxDepth", i, j), Shader_Float);
            }
        }
    }

    source += DeclareInput("v_Color", Shader_Vector4);

    // Begin main()
    source += "\nvoid main(void)\n{\n";

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
        source += "    fragColor = v_Color * texture(diffTex, gl_PointCoord);\n";
    else
        source += "    fragColor = v_Color;\n";

    source += CameraExposureOutput;
    source += "}\n";
    // End of main()

    DumpFSSource(source);

    GLShaderStatus status = GLShaderStatus::OK;
    if (auto fs = GLFragmentShader::create(source, status); status == GLShaderStatus::OK)
        return fs;

    return GLFragmentShader{};
}

std::shared_ptr<CelestiaGLProgram>
buildProgram(const ShaderProperties& props, bool fisheyeEnabled)
{
    GLVertexShader vs;
    GLFragmentShader fs;

    if (props.lightModel == LightingModel::RingIllumModel)
    {
        vs = buildRingsVertexShader(props, fisheyeEnabled);
        fs = buildRingsFragmentShader(props);
    }
    else if (props.lightModel == LightingModel::AtmosphereModel)
    {
        vs = buildAtmosphereVertexShader(props, fisheyeEnabled);
        fs = buildAtmosphereFragmentShader(props);
    }
    else if (props.lightModel == LightingModel::EmissiveModel)
    {
        vs = buildEmissiveVertexShader(props, fisheyeEnabled);
        fs = buildEmissiveFragmentShader(props);
    }
    else if (props.lightModel == LightingModel::ParticleModel)
    {
        vs = buildParticleVertexShader(props, fisheyeEnabled);
        fs = buildParticleFragmentShader(props);
    }
    else
    {
        vs = buildVertexShader(props, fisheyeEnabled);
        fs = buildFragmentShader(props);
    }

    GLShaderStatus status = GLShaderStatus::OK;
    GLProgram program;
    if (vs.isValid() && fs.isValid())
    {
        auto builder = GLProgramBuilder::create(status);
        if (status == GLShaderStatus::OK)
        {
            builder.attach(std::move(vs));
            builder.attach(std::move(fs));
            if (props.effects == LightingEffects::AtmosphereDualSource)
            {
                builder.bindFragmentOutput(0, 0, "fragColor");
                builder.bindFragmentOutput(0, 1, "atmosphereTransmission");
            }
            program = builder.link(status);
        }
    }
    else
    {
        status = GLShaderStatus::CompileError;
    }

    if (status != GLShaderStatus::OK)
        return nullptr;

    return std::make_shared<CelestiaGLProgram>(std::move(program), props);
}

std::shared_ptr<CelestiaGLProgram>
buildProgram(std::string_view vs, std::string_view fs, bool fisheyeEnabled,
             StaticShaderOptions options = StaticShaderOptions::None)
{
    std::string_view toneMapDefine =
        util::is_set(options, StaticShaderOptions::ToneMap) ? "#define TONE_MAP\n"sv : ""sv;
    std::string_view toneMapCurveDefine;
    if (util::is_set(options, StaticShaderOptions::ToneMapACES))
        toneMapCurveDefine = "#define TONE_MAP_ACES\n"sv;
    else if (util::is_set(options, StaticShaderOptions::ToneMapReinhard))
        toneMapCurveDefine = "#define TONE_MAP_REINHARD\n"sv;
    std::string_view billboardDefine =
        util::is_set(options, StaticShaderOptions::Billboard) ? "#define BILLBOARD\n"sv : ""sv;
    std::string_view fisheyeDefine =
        fisheyeEnabled ? "#define FISHEYE_PROJECTION\n"sv : ""sv;
    std::string_view convertToSRGBDefine =
        util::is_set(options, StaticShaderOptions::ConvertToSRGB) ? "#define CONVERT_TO_SRGB\n"sv : ""sv;
    std::string_view preserveDepthDefine =
        util::is_set(options, StaticShaderOptions::PreserveDepth) ? "#define PRESERVE_DEPTH\n"sv : ""sv;
    auto version = VersionHeader;
    if (util::is_set(options, StaticShaderOptions::MultisampleDepth))
    {
        if (fs.find("MULTISAMPLE_DEPTH") == std::string_view::npos)
            return nullptr;
#ifdef GL_ES
        version = gl::checkVersion(gl::GLES_3_1)
            ? "#version 310 es\n"sv
            : "#version 300 es\n#extension GL_ANGLE_texture_multisample : require\n"sv;
#endif
        preserveDepthDefine = "#define PRESERVE_DEPTH\n#define MULTISAMPLE_DEPTH\n"sv;
    }
    std::string_view surfaceBrightnessDefine =
        util::is_set(options, StaticShaderOptions::SurfaceBrightness) ? "#define SURFACE_BRIGHTNESS\n"sv : ""sv;
    std::string_view bloomDefine =
        util::is_set(options, StaticShaderOptions::Bloom) ? "#define BLOOM\n"sv : ""sv;
    std::string_view bloomPrefilterDefine =
        util::is_set(options, StaticShaderOptions::BloomPrefilter) ? "#define BLOOM_PREFILTER\n"sv : ""sv;
    std::string_view bloomCoarseDefine =
        util::is_set(options, StaticShaderOptions::BloomCoarse) ? "#define BLOOM_COARSE\n"sv : ""sv;
    std::string_view singleSampleDiskDefine =
        util::is_set(options, StaticShaderOptions::SingleSampleDisk) ? "#define SINGLE_SAMPLE_DISK\n"sv : ""sv;
    std::string_view calibratedDefine =
        util::is_set(options, StaticShaderOptions::CalibratedLighting) ? "#define CALIBRATED_LIGHTING\n"sv : ""sv;
    std::string vsSrc = fmt::format("{}{}{}{}{}{}{}{}{}\n", version, CommonHeader, VertexHeader, billboardDefine, fisheyeDefine, calibratedDefine, VPFunction(fisheyeEnabled), PointVPFunction, vs);
    std::string_view transparentDefine =
        util::is_set(options, StaticShaderOptions::TransparentBackground) ? "#define TRANSPARENT_BACKGROUND\n"sv : ""sv;
    std::string fsSrc = fmt::format("{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}\n", version, CommonHeader, calibratedDefine, FragmentHeader, toneMapDefine, toneMapCurveDefine, billboardDefine, fisheyeDefine, convertToSRGBDefine, preserveDepthDefine, surfaceBrightnessDefine, bloomDefine, bloomPrefilterDefine, bloomCoarseDefine, singleSampleDiskDefine, transparentDefine, fs);

    DumpVSSource(vsSrc);
    DumpFSSource(fsSrc);

    GLShaderStatus status = GLShaderStatus::OK;
    auto _vs = GLVertexShader::create(vsSrc, status);
    auto _fs = GLFragmentShader::create(fsSrc, status);

    GLProgram program;
    if (_vs.isValid() && _fs.isValid())
    {
        auto builder = GLProgramBuilder::create(status);
        if (status == GLShaderStatus::OK)
        {
            builder.attach(std::move(_vs));
            builder.attach(std::move(_fs));
            program = builder.link(status);
        }
    }
    else
    {
        status = GLShaderStatus::CompileError;
    }

    if (status != GLShaderStatus::OK)
        return nullptr;

    return std::make_unique<CelestiaGLProgram>(std::move(program));
}

} // end unnamed namespace

bool
ShaderProperties::usesShadows() const
{
    return shadowCounts != ShadowMask::None || hasLocalShadowMap();
}

unsigned int
ShaderProperties::getEclipseShadowCountForLight(unsigned int lightIndex) const
{
    return static_cast<unsigned int>((shadowCounts >> lightIndex * ShadowBitsPerLight) & ShadowMask::Eclipse);
}

bool
ShaderProperties::hasEclipseShadows() const
{
    return util::is_set(shadowCounts, ShadowMask::AnyEclipse);
}

void
ShaderProperties::setEclipseShadowCountForLight(unsigned int lightIndex, unsigned int shadowCount)
{
    assert(shadowCount <= MaxShaderEclipseShadows);
    assert(lightIndex < MaxShaderLights);
    if (shadowCount <= MaxShaderEclipseShadows && lightIndex < MaxShaderLights)
    {
        shadowCounts &= ~(ShadowMask::Eclipse << lightIndex * ShadowBitsPerLight);
        shadowCounts |= static_cast<ShadowMask>(shadowCount) << lightIndex * ShadowBitsPerLight;
    }
}

bool
ShaderProperties::hasRingShadowForLight(unsigned int lightIndex) const
{
    return util::is_set(shadowCounts, ShadowMask::Ring << lightIndex * ShadowBitsPerLight);
}

bool
ShaderProperties::hasRingShadows() const
{
    return util::is_set(shadowCounts, ShadowMask::AnyRing);
}

void
ShaderProperties::setRingShadowForLight(unsigned int lightIndex, bool enabled)
{
    assert(lightIndex < MaxShaderLights);
    if (lightIndex < MaxShaderLights)
        util::set_or_unset(shadowCounts, ShadowMask::Ring << lightIndex * ShadowBitsPerLight, enabled);
}

bool
ShaderProperties::hasSelfShadowForLight(unsigned int lightIndex) const
{
    return util::is_set(shadowCounts, ShadowMask::Self << lightIndex * ShadowBitsPerLight);
}

bool
ShaderProperties::hasSelfShadows() const
{
    return util::is_set(shadowCounts, ShadowMask::AnySelf);
}

void
ShaderProperties::setSelfShadowForLight(unsigned int lightIndex, bool enabled)
{
    assert(lightIndex < MaxShaderLights);
    if (lightIndex < MaxShaderLights)
        util::set_or_unset(shadowCounts, ShadowMask::Self << lightIndex * ShadowBitsPerLight, enabled);
}

bool
ShaderProperties::hasCloudShadowForLight(unsigned int lightIndex) const
{
    return util::is_set(shadowCounts, ShadowMask::Cloud << lightIndex * ShadowBitsPerLight);
}

bool
ShaderProperties::hasCloudShadows() const
{
    return util::is_set(shadowCounts, ShadowMask::AnyCloud);
}

bool
ShaderProperties::hasShadowMap() const
{
    return util::is_set(texUsage, TexUsage::ShadowMapTexture);
}

bool
ShaderProperties::hasLocalShadowMap() const
{
    return hasShadowMap() && util::is_set(texUsage, TexUsage::LocalShadowMap);
}

void
ShaderProperties::setCloudShadowForLight(unsigned int lightIndex, bool enabled)
{
    assert(lightIndex < MaxShaderLights);
    if (lightIndex < MaxShaderLights)
        util::set_or_unset(shadowCounts, ShadowMask::Cloud << lightIndex * ShadowBitsPerLight, enabled);
}

bool
ShaderProperties::hasShadowsForLight(unsigned int light) const
{
    assert(light < MaxShaderLights);
    return getEclipseShadowCountForLight(light) != 0 ||
           hasRingShadowForLight(light)    ||
           hasSelfShadowForLight(light)    ||
           hasCloudShadowForLight(light)  ||
           (light == 0 && hasLocalShadowMap());
}

bool
ShaderProperties::hasTextureCoordTransform() const
{
    return util::is_set(texUsage, TexUsage::TextureCoordTransform);
}

bool
ShaderProperties::hasSpecular() const
{
    return util::is_set(lightModel, LightingModel::PerPixelSpecularModel);
}

bool
ShaderProperties::hasScattering() const
{
    return util::is_set(texUsage, TexUsage::Scattering);
}

bool
ShaderProperties::isViewDependent() const
{
    switch (lightModel)
    {
    case LightingModel::DiffuseModel:
    case LightingModel::ParticleDiffuseModel:
    case LightingModel::EmissiveModel:
    case LightingModel::UnlitModel:
        return false;
    default:
        return true;
    }
}

bool
ShaderProperties::usesTangentSpaceLighting() const
{
    return util::is_set(texUsage, TexUsage::NormalTexture);
}

bool
ShaderProperties::derivesTerrainNormals() const
{
    return nLights > 0 && (!usesTangentSpaceLighting() || regionalSlopes);
}

bool ShaderProperties::usePointSize() const
{
    return util::is_set(texUsage, TexUsage::PointSprite | TexUsage::StaticPointSize);
}

std::size_t
std::hash<ShaderProperties>::operator()(const ShaderProperties& props) const
{
    std::size_t seed = 0;
    boost::hash_combine(seed, props.texUsage);
    boost::hash_combine(seed, props.nLights);
    boost::hash_combine(seed, props.shadowCounts);
    boost::hash_combine(seed, props.effects);
    boost::hash_combine(seed, props.fishEyeOverride);
    boost::hash_combine(seed, props.lightModel);
    boost::hash_combine(seed, props.separateRayleighMieScaleHeights);
    boost::hash_combine(seed, props.multipleScattering);
    boost::hash_combine(seed, props.applyCameraExposure);
    boost::hash_combine(seed, props.animatedMesh);
    boost::hash_combine(seed, props.regionalSlopes);
    return seed;
}

std::size_t
std::hash<StaticShaderProperties>::operator()(const StaticShaderProperties& props) const
{
    std::size_t seed = 0;
    boost::hash_combine(seed, props.shader);
    boost::hash_combine(seed, props.options);
    return seed;
}

ShaderManager::ShaderManager()
{
#if defined(_DEBUG) || defined(DEBUG) || 1
    // Only write to shader log file if this is a debug build

    if (g_shaderLogFile == nullptr)
#ifdef _WIN32
        g_shaderLogFile = new std::ofstream("shaders.log");
#else
        g_shaderLogFile = new std::ofstream("/tmp/celestia-shaders.log");
#endif

#endif
}

CelestiaGLProgram*
ShaderManager::getShader(const ShaderProperties& props)
{
    auto [it, inserted] = m_dynamicShaders.try_emplace(props);
    if (inserted)
    {
        it->second = buildProgram(props, m_fisheyeEnabled);
        if (!it->second)
        {
            it->second = getErrorProgram();
        }
        else
        {
            it->second->setCameraExposure(m_cameraExposure);
            it->second->setPhysicalLightScale(m_physicalLightScale);
        }
    }

    return it->second.get();
}

CelestiaGLProgram*
ShaderManager::getShader(StaticShader staticShader, StaticShaderOptions options)
{
    StaticShaderProperties props{ staticShader, options };
    auto [it, inserted] = m_staticShaders.try_emplace(props);
    if (inserted)
    {
        it->second = loadShader(props);
        // Exposure, bloom and volumetric galaxies have their own fallbacks.
        if (!it->second && !isExposureShader(staticShader) && !isBloomShader(staticShader)
            && staticShader != StaticShader::GalaxyVolume && staticShader != StaticShader::SurfacePsf
            && !util::is_set(options, StaticShaderOptions::MultisampleDepth))
            it->second = getErrorProgram();
    }

    return it->second.get();
}

std::shared_ptr<CelestiaGLProgram>
ShaderManager::loadShader(StaticShaderProperties props)
{
    auto name = StaticShaderBaseNames[static_cast<std::size_t>(props.shader)];
    auto vertexName = isExposureShader(props.shader) ? "exposure"sv : name;
    auto vs = ReadShaderFile(ShaderDirectory / util::U8Path(fmt::format("{}_vert.glsl", vertexName)));
    if (vs.empty())
        return nullptr;

    auto fs = ReadShaderFile(ShaderDirectory / util::U8Path(fmt::format("{}_frag.glsl", name)));
    if (fs.empty())
        return nullptr;

    std::shared_ptr<CelestiaGLProgram> result = buildProgram(vs, fs, m_fisheyeEnabled, props.options);
    if (result)
    {
        result->setCameraExposure(m_cameraExposure);
        result->setPhysicalLightScale(m_physicalLightScale);
    }

    return result;
}

std::shared_ptr<CelestiaGLProgram>
ShaderManager::getErrorProgram()
{
    if (!m_errorProgram)
    {
        GLShaderStatus status;
        auto program = CreateErrorProgram(m_fisheyeEnabled, status);
        if (status == GLShaderStatus::OK)
            m_errorProgram = std::make_shared<CelestiaGLProgram>(std::move(program));
    }

    return m_errorProgram;
}

void ShaderManager::setFisheyeEnabled(bool enabled)
{
    m_fisheyeEnabled = enabled;
}

void ShaderManager::setCameraExposure(float exposure)
{
    if (m_cameraExposure == exposure)
        return;

    m_cameraExposure = exposure;
    auto updateExposure = [exposure](const auto& shaders)
    {
        for (const auto& [props, shader] : shaders)
        {
            if (shader)
                shader->setCameraExposure(exposure);
        }
    };
    updateExposure(m_dynamicShaders);
    updateExposure(m_staticShaders);
}

void ShaderManager::setPhysicalLightScale(float scale)
{
    if (m_physicalLightScale == scale)
        return;

    m_physicalLightScale = scale;
    auto updateScale = [scale](const auto& shaders)
    {
        for (const auto& [props, shader] : shaders)
        {
            if (shader)
                shader->setPhysicalLightScale(scale);
        }
    };
    updateScale(m_dynamicShaders);
    updateScale(m_staticShaders);
}

CelestiaGLProgram::CelestiaGLProgram(GLProgram&& _program,
                                     const ShaderProperties& _props) :
    program(std::move(_program)),
    props(_props)
{
    initParameters();
    initSamplers();
    if (props.effects == LightingEffects::CalibratedEmission)
    {
        emissiveScale = floatParam("emissiveScale");
        emissiveScale = 1.0f;
        materialEmission = vec3Param("materialEmission");
        materialEmission = Eigen::Vector3f::Zero();
    }
    if (props.effects == LightingEffects::SurfaceEmission)
    {
        nightEmissiveScale = floatParam("nightEmissiveScale");
        nightEmissiveScale = 1.0f;
        materialEmissiveScale = floatParam("materialEmissiveScale");
        materialEmissiveScale = 1.0f;
        materialEmission = vec3Param("materialEmission");
        materialEmission = Eigen::Vector3f::Zero();
    }
}

CelestiaGLProgram::CelestiaGLProgram(GLProgram&& _program) :
    program(std::move(_program))
{
    initCommonParameters();
}

void CelestiaGLProgram::setCameraExposure(float exposure)
{
    if (cameraExposure != exposure)
    {
        cameraExposure = exposure;
        cameraExposureDirty = true;
    }
}

void CelestiaGLProgram::setPhysicalLightScale(float scale)
{
    if (physicalLightScale != scale)
    {
        physicalLightScale = scale;
        physicalLightScaleDirty = true;
    }
}

void CelestiaGLProgram::use() const
{
    program.use();
    if (cameraExposureDirty)
    {
        if (cameraExposureLocation != -1)
            glUniform1f(cameraExposureLocation, cameraExposure);
        cameraExposureDirty = false;
    }
    if (physicalLightScaleDirty)
    {
        if (physicalLightScaleLocation != -1)
            glUniform1f(physicalLightScaleLocation, physicalLightScale);
        physicalLightScaleDirty = false;
    }
}

FloatShaderParameter
CelestiaGLProgram::floatParam(const char *paramName)
{
    return FloatShaderParameter(program.getID(), paramName);
}

IntegerShaderParameter
CelestiaGLProgram::intParam(const char *paramName)
{
    return IntegerShaderParameter(program.getID(), paramName);
}

IntegerShaderParameter
CelestiaGLProgram::samplerParam(const char *paramName)
{
    return IntegerShaderParameter(program.getID(), paramName);
}

Vec2ShaderParameter
CelestiaGLProgram::vec2Param(const char *paramName)
{
    return Vec2ShaderParameter(program.getID(), paramName);
}

Vec3ShaderParameter
CelestiaGLProgram::vec3Param(const char *paramName)
{
    return Vec3ShaderParameter(program.getID(), paramName);
}

Vec4ShaderParameter
CelestiaGLProgram::vec4Param(const char *paramName)
{
    return Vec4ShaderParameter(program.getID(), paramName);
}

Mat3ShaderParameter
CelestiaGLProgram::mat3Param(const char *paramName)
{
    return Mat3ShaderParameter(program.getID(), paramName);
}

Mat4ShaderParameter
CelestiaGLProgram::mat4Param(const char *paramName)
{
    return Mat4ShaderParameter(program.getID(), paramName);
}

int
CelestiaGLProgram::attribIndex(const char *paramName) const
{
    return glGetAttribLocation(program.getID(), paramName);
}

void
CelestiaGLProgram::initCommonParameters()
{
    ModelViewMatrix = mat4Param("ModelViewMatrix");
    ProjectionMatrix = mat4Param("ProjectionMatrix");
    MVPMatrix = mat4Param("MVPMatrix");
    if (props.animatedMesh)
    {
        nodeTransform = mat4Param("nodeTransform");
        nodeNormalMatrix = mat3Param("nodeNormalMatrix");
    }
    cameraExposureLocation = glGetUniformLocation(program.getID(), "cameraExposure");
    physicalLightScaleLocation = glGetUniformLocation(program.getID(), "physicalLightScale");
    lineWidthX = floatParam("lineWidthX");
    lineWidthY = floatParam("lineWidthY");
}

void
CelestiaGLProgram::initAtmosphereParameters()
{
    mieCoeff = vec3Param("mieCoeff");
    mieExtinction = vec3Param("mieExtinction");
    mieScaleHeight = floatParam("mieH");
    miePhaseAsymmetry = floatParam("mieK");
    rayleighCoeff = vec3Param("rayleighCoeff");
    if (props.separateRayleighMieScaleHeights)
        rayleighScaleHeight = floatParam("rayleighH");
    atmosphereRadius = vec3Param("atmosphereRadius");
    solidRadius = floatParam("solidRadius");
    modelUnitsPerRadius = floatParam("modelUnitsPerRadius");
    hasAtmosphereShell = intParam("hasAtmosphereShell");
    atmosphereSegmentCount = intParam("atmosphereSegmentCount");
    atmosphereExtinctionThreshold = floatParam("atmosphereExtinctionThreshold");
    extinctionCoeff = vec3Param("extinctionCoeff");
}

void
CelestiaGLProgram::initRingParameters()
{
    if (util::is_set(props.texUsage, TexUsage::RingShadowTexture))
    {
        ringWidth            = floatParam("ringWidth");
        ringRadius           = floatParam("ringRadius");
        ringPlane            = vec4Param("ringPlane");
        ringCenter           = vec3Param("ringCenter");
        ringScale            = vec3Param("ringScale");
    }
    else if (props.lightModel == LightingModel::RingIllumModel)
    {
        ringWidth            = floatParam("ringWidth");
        ringRadius           = floatParam("ringRadius");
        ringHalf             = floatParam("ringHalf");
        ringAtmosphereRadius = floatParam("ringAtmosphereRadius");
        if (util::is_set(props.texUsage, TexUsage::ScreenRing))
        {
            ringPass = floatParam("ringPass");
            ringFromPixel = mat3Param("ringFromPixel");
        }
        if (util::is_set(props.texUsage, TexUsage::ClipFarPlane))
            ringFarClipPlane = vec4Param("ringFarClipPlane");
    }
}

void
CelestiaGLProgram::initParameters()
{
    initCommonParameters();
    for (unsigned int i = 0; i < props.nLights; i++)
    {
        lights.direction[i]  = vec3Param(LightProperty(i, "direction").c_str());
        lights.diffuse[i]    = vec3Param(LightProperty(i, "diffuse").c_str());
        lights.specular[i]   = vec3Param(LightProperty(i, "specular").c_str());
        lights.halfVector[i] = vec3Param(LightProperty(i, "halfVector").c_str());
        if (util::is_set(props.texUsage, TexUsage::NightTexture))
            lights.brightness[i] = floatParam(LightProperty(i, "brightness").c_str());
        if (props.lightModel == LightingModel::AtmosphereModel || props.hasScattering())
            lights.color[i] = vec3Param(LightProperty(i, "color").c_str());

        if (props.hasRingShadowForLight(i))
            ringShadowLOD[i] = floatParam(IndexedParameter("ringShadowLOD", i).c_str());
        for (unsigned int j = 0; j < props.getEclipseShadowCountForLight(i); j++)
        {
            shadows[i][j].texGenS =
                vec4Param(IndexedParameter("shadowTexGenS", i, j).c_str());
            shadows[i][j].texGenT =
                vec4Param(IndexedParameter("shadowTexGenT", i, j).c_str());
            shadows[i][j].falloff =
                floatParam(IndexedParameter("shadowFalloff", i, j).c_str());
            shadows[i][j].maxDepth =
                floatParam(IndexedParameter("shadowMaxDepth", i, j).c_str());
            shadows[i][j].geometry =
                vec4Param(IndexedParameter("shadowGeometry", i, j).c_str());
            shadows[i][j].sourceRadius =
                vec4Param(IndexedParameter("shadowSourceRadius", i, j).c_str());
        }
    }

    if (props.hasTextureCoordTransform())
    {
        for (unsigned int i = 0; i < texCoordTransforms.size(); ++i)
            texCoordTransforms[i] = vec4Param(fmt::format("texCoordTransform[{}]", i).c_str());
    }

    if (props.hasSpecular())
        shininess            = floatParam("shininess");

    if (props.isViewDependent() || props.hasScattering())
        eyePosition          = vec3Param("eyePosition");

    opacity      = floatParam("opacity");
    ambientColor = vec3Param("ambientColor");

    initRingParameters();

    textureOffset = floatParam("texCoordOffset");

    if (util::is_set(props.texUsage, TexUsage::CloudShadowTexture))
    {
        cloudHeight         = floatParam("cloudHeight");
        shadowTextureOffset = floatParam("cloudShadowTexOffset");
    }

    if (props.effects == LightingEffects::CloudLighting)
        cloudHorizon = floatParam("cloudHorizon");

    if (util::is_set(props.texUsage, TexUsage::ShadowMapTexture))
        ShadowMatrix0       = mat4Param("ShadowMatrix0");

    if (props.hasScattering())
        initAtmosphereParameters();

    if (util::is_set(props.lightModel, LightingModel::LunarLambertModel))
        lunarLambert         = floatParam("lunarLambert");

    if (props.usePointSize())
        pointScale           = floatParam("pointScale");

    if (util::is_set(props.texUsage, TexUsage::LineAsTriangles))
    {
        lineWidthX           = floatParam("lineWidthX");
        lineWidthY           = floatParam("lineWidthY");
        lineEdge             = floatParam("lineEdge");
    }
}

void
CelestiaGLProgram::initSamplers()
{
    program.use();
    if (props.hasEclipseShadows())
        samplerParam("eclipseProfileTex") = static_cast<int>(celestia::engine::EclipseTextureUnit);

    if (props.lightModel == LightingModel::GltfModel)
        celestia::engine::initGltfSamplers(*this);

    unsigned int nSamplers = 0;

    if (util::is_set(props.texUsage, TexUsage::Terrain))
    {
        samplerParam("heightMap") = 8; // after seven surface maps and ring
        heightRange = vec2Param("heightRange");
        terrainAxes = vec3Param("terrainAxes");
        terrainEye = vec3Param("terrainEye");
        samplerParam("heightDetail") = 9;
        samplerParam("heightFallback") = 11; // unit 10 is the multiple-scattering LUT
        for (unsigned i = 0; i < RegionMaps.size(); ++i)
        {
            if (!util::is_set(props.texUsage, RegionMaps[i]))
                continue;
            samplerParam(fmt::format("regionTex{}", i).c_str()) = RegionMapUnits[i];
            regionTransforms[i] = vec4Param(fmt::format("regionTransform{}", i).c_str());
        }
        regionLoaded = vec3Param("regionLoaded");
        if (props.regionalSlopes)
            regionalBaseLocation = glGetUniformLocation(program.getID(), "regionalBase[0]");
        uncoveredColor = vec3Param("uncoveredColor");
        wideHeights = intParam("wideHeights");
        heightLevels = floatParam("heightLevels");
        heightTile = vec4Param("heightTile");
        heightWindowFade = floatParam("heightWindowFade");
        heightPages = intParam("heightPages");
    }

    if (util::is_set(props.texUsage, TexUsage::DiffuseTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "diffTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::NormalTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "normTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::SpecularTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "specTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::NightTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "nightTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::EmissiveTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "emissiveTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::OverlayTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "overlayTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }
    if (util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture))
        samplerParam("groundAlbedoTex") = nSamplers++;

    if (util::is_set(props.texUsage, TexUsage::CloudShadowTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "cloudShadowTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::RingShadowTexture))
    {
        if (GLint slot = glGetUniformLocation(program.getID(), "ringTex"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }

    if (util::is_set(props.texUsage, TexUsage::ShadowMapTexture))
    {
        if (props.hasLocalShadowMap())
            floatParam("shadowBiasScale") = 1.0f;
        if (GLint slot = glGetUniformLocation(program.getID(), "shadowMapTex0"); slot != -1)
            glUniform1i(slot, nSamplers);
        nSamplers++;
    }
    if (props.multipleScattering)
    {
        // Terrain reserves units 8 and 9 for its base and detail height maps.
        scatterUnit = util::is_set(props.texUsage, TexUsage::Terrain) ? 10u : nSamplers;
        glUniform1i(glGetUniformLocation(program.getID(), "multipleScatteringTex"), scatterUnit);
    }
}

void
CelestiaGLProgram::setLightParameters(const LightingState& ls,
                                      Color materialDiffuse,
                                      Color materialSpecular,
                                      Color materialEmissive,
                                      bool applySurfaceReflectance,
                                      float textureCalibrationScale)
{
    setLightParameters(ls,
                       materialDiffuse.toVector3(),
                       materialSpecular.toVector3(),
                       materialEmissive.toVector3(),
                       materialDiffuse.alpha(),
                       applySurfaceReflectance,
                       textureCalibrationScale);
}

void
CelestiaGLProgram::setLightParameters(const LightingState& ls,
                                      const Eigen::Vector3f& materialDiffuse,
                                      const Eigen::Vector3f& materialSpecular,
                                      const Eigen::Vector3f& materialEmissive,
                                      float materialOpacity,
                                      bool applySurfaceReflectance,
                                      float textureCalibrationScale)
{
    unsigned int nLights = std::min(MaxShaderLights, ls.nLights);
    float reflectanceScale = applySurfaceReflectance ? ls.surfaceReflectanceScale : 1.0f;
    if (ls.calibrated && applySurfaceReflectance)
        reflectanceScale *= textureCalibrationScale;
    float totalIrradiance = 0.0f;
    for (unsigned int i = 0; i < nLights; ++i)
        totalIrradiance += ls.lights[i].irradiance;

    for (unsigned int i = 0; i < nLights; i++)
    {
        const DirectionalLight& light = ls.lights[i];

        const Eigen::Vector3f tint = light.color.toVector3().cwiseProduct(light.atmosphericTint);
        Eigen::Vector3f lightColor = tint * (light.irradiance * ls.radianceScale);
        lights.color[i] = ls.calibrated ? lightColor : tint;
        lights.direction[i] = light.direction_obj;
        lights.diffuse[i] = lightColor.cwiseProduct(materialDiffuse) * reflectanceScale;
        // Preserve relative illumination for night-texture blending.
        lights.brightness[i] = ls.calibrated
            ? (totalIrradiance > 0.0f ? tint.maxCoeff() * light.irradiance / totalIrradiance : 0.0f)
            : lightColor.maxCoeff();
        lights.specular[i] = lightColor.cwiseProduct(materialSpecular);

        Eigen::Vector3f halfAngle_obj = ls.eyeDir_obj + light.direction_obj;
        if (halfAngle_obj.norm() != 0.0f)
            halfAngle_obj.normalize();
        lights.halfVector[i] = halfAngle_obj;
    }

    eyePosition = ls.eyePos_obj;
    if (props.effects == LightingEffects::SurfaceEmission)
    {
        ambientColor = ls.ambientColor.cwiseProduct(materialDiffuse);
        materialEmission = materialEmissive;
    }
    else
    {
        ambientColor = ls.ambientColor.cwiseProduct(materialDiffuse) + materialEmissive;
    }
    opacity = materialOpacity;
}

/** Set GLSL shader constants for shadows from ellipsoid occluders; shadows from
 *  irregular objects are not handled yet.
 *  \param scaleFactors the scale factors of the object being shadowed
 *  \param orientation orientation of the object being shadowed
 */
void
CelestiaGLProgram::setEclipseShadowParameters(const LightingState& ls,
                                              const Eigen::Vector3f& scaleFactors,
                                              const Eigen::Quaternionf& orientation)
{
    // Compute the transformation from model to world coordinates
    Eigen::Affine3f rotation(orientation.conjugate());
    Eigen::Matrix4f modelToWorld = (rotation * Eigen::Scaling(scaleFactors)).matrix();

    floatParam("eclipseLinearOutput") = celestia::gl::sRGBRendering ? 1.f : 0.f;
    std::array<celestia::engine::EclipseTexture::Row, MaxShaderLights * MaxShaderEclipseShadows> rows;

    for (unsigned int li = 0;
         li < std::min(ls.nLights, MaxShaderLights);
         li++)
    {
        if (ls.shadows[li] != nullptr)
        {
            auto nShadows = std::min(MaxShaderEclipseShadows, static_cast<unsigned int>(ls.shadows[li]->size()));

            for (unsigned int i = 0; i < nShadows; i++)
            {
                const EclipseShadow& shadow = (*ls.shadows[li])[i];
                CelestiaGLProgramShadow& shadowParams = shadows[li][i];

                const unsigned int row = li * MaxShaderEclipseShadows + i;
                Eigen::Vector4f geometry(0, shadow.casterRadius, 0, static_cast<float>(row));
                if (shadow.angularVisibility)
                {
                    geometry.x() = -shadow.sunAngularRadius;
                    geometry.w() = shadow.limbOffset;
                }
                if (shadow.profile != nullptr)
                {
                    rows[row] = shadow.profile;
                    geometry.x() = shadow.profile->adaptive ? 1.f : 0.f;
                    geometry.z() = shadow.profile->radius;
                }
                shadowParams.geometry = geometry;

                // Compute a transformation that will rotate points in world space to shadow space
                Eigen::Vector3f u = shadow.direction.unitOrthogonal();
                if (shadow.angularVisibility && !shadow.origin.isZero())
                    u = -shadow.origin.normalized();
                Eigen::Vector3f v = u.cross(shadow.direction);
                Eigen::Matrix4f shadowRotation;
                shadowRotation << u.transpose(),                0.0f,
                                  v.transpose(),                0.0f,
                                  shadow.direction.transpose(), 0.0f,
                                  0.0f, 0.0f, 0.0f,             1.0f;

                // Compose the world-to-shadow matrix
                Eigen::Matrix4f worldToShadow = shadowRotation *
                                                Eigen::Affine3f(Eigen::Translation3f(-shadow.origin)).matrix();
                if (shadow.angularVisibility)
                    worldToShadow = shadowRotation;
                worldToShadow.topLeftCorner<3, 3>() *= shadow.worldToSphere;

                // Keep zero at the axis: adding and subtracting 0.5 loses tiny offsets.
                Eigen::Matrix4f m = worldToShadow * modelToWorld;

                shadowParams.texGenS = m.row(0);
                shadowParams.texGenT = m.row(1);
                // Project the source at the fragment, not the receiver center.
                Eigen::Vector4f source = m.row(2).transpose() * shadow.sunAngularRadius;
                source.w() = shadow.sourceRadius;
                shadowParams.sourceRadius = source;
            }
        }
    }
    eclipseTexture.bind(rows);
}

void
CelestiaGLProgram::setRingShadowParameters(const LightingState& ls,
                                           const Eigen::Vector3f& scale)
{
    const RingSystem& rings = *ls.shadowingRingSystem;
    ringRadius = rings.innerRadius;
    ringWidth = 1.0f / (rings.outerRadius - rings.innerRadius);
    ringPlane = Eigen::Hyperplane<float, 3>(ls.ringPlaneNormal, ls.ringCenter).coeffs();
    ringCenter = ls.ringCenter;
    ringScale = scale;

    for (unsigned int lightIndex = 0; lightIndex < props.nLights; ++lightIndex)
    {
        if (props.hasRingShadowForLight(lightIndex))
            ringShadowLOD[lightIndex] = ls.ringShadows[lightIndex].texLod;
    }
}

// Set the scattering and absorption shader parameters for atmosphere simulation.
// They are from standard units to the normalized system used by the shaders.
// atmPlanetRadius - the radius in km of the planet with the atmosphere
// objRadius - the radius in km of the object we're rendering
// skySphereRadius - the finite outer radius of the atmosphere in km
void
CelestiaGLProgram::setAtmosphereParameters(const Atmosphere& atmosphere,
                                           float atmPlanetRadius,
                                           float objRadius,
                                           float skySphereRadius,
                                           unsigned int segmentCount,
                                           float extinctionThreshold,
                                           GLuint scatteringTexture,
                                           float terrainInnerRadius)
{
    float sourceMieScaleHeight = props.separateRayleighMieScaleHeights
        ? atmosphere.mieScaleHeight : atmosphere.getLegacyScaleHeight();
    const bool mergeHeights = !props.separateRayleighMieScaleHeights && atmosphere.hasValidScaleHeights();
    auto scaledMie = [&](Eigen::Vector3f coeff) -> Eigen::Vector3f
    {
        if (mergeHeights)
            coeff = coeff * atmosphere.mieScaleHeight / sourceMieScaleHeight;
        return coeff * objRadius;
    };
    Eigen::Vector3f tMieCoeff = scaledMie(atmosphere.mieCoeff);
    Eigen::Vector3f tMieExtinction = tMieCoeff + scaledMie(atmosphere.mieAbsorption);
    Eigen::Vector3f tRayleighCoeff   = atmosphere.rayleighCoeff * objRadius;
    Eigen::Vector3f tAbsorptionCoeff = atmosphere.absorptionCoeff * objRadius;

    float r = skySphereRadius / objRadius;
    atmosphereRadius = Eigen::Vector3f(r, r * r, atmPlanetRadius / objRadius);
    if (needsTransmission(props))
        solidRadius = terrainInnerRadius * (atmPlanetRadius / objRadius);
    atmosphereSegmentCount = static_cast<int>(segmentCount);
    atmosphereExtinctionThreshold = extinctionThreshold;

    mieCoeff = tMieCoeff;
    mieExtinction = tMieExtinction;
    if (props.multipleScattering)
    {
        glActiveTexture(GL_TEXTURE0 + scatterUnit);
        glBindTexture(GL_TEXTURE_2D, scatteringTexture);
        glActiveTexture(GL_TEXTURE0);
    }
    mieScaleHeight = objRadius / sourceMieScaleHeight;

    // The scattering shaders use the Schlick approximation to the
    // Henyey-Greenstein phase function because it's slightly faster
    // to compute. Convert the HG asymmetry parameter to the Schlick
    // parameter.
    float g = atmosphere.miePhaseAsymmetry;
    miePhaseAsymmetry = atmosphere.multipleScattering ? celestia::engine::schlickParameter(g)
                                                     : 1.55f * g - 0.55f * g * g * g;

    rayleighCoeff = tRayleighCoeff;
    if (props.separateRayleighMieScaleHeights)
        rayleighScaleHeight = objRadius / atmosphere.rayleighScaleHeight;

    extinctionCoeff = tRayleighCoeff + tMieExtinction + tAbsorptionCoeff;
}

void
CelestiaGLProgram::setMVPMatrices(const Eigen::Matrix4f& p, const Eigen::Matrix4f& m)
{
    ProjectionMatrix = p;
    ModelViewMatrix = m;
    MVPMatrix = p * m;
}
