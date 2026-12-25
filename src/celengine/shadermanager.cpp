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

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <ostream>
#include <string_view>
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

namespace
{
constexpr TexUsage TransformableTexturesMask = TexUsage::DiffuseTexture
                                             | TexUsage::SpecularTexture
                                             | TexUsage::NormalTexture
                                             | TexUsage::NightTexture
                                             | TexUsage::EmissiveTexture
                                             | TexUsage::OverlayTexture
                                             | TexUsage::GroundAlbedoTexture;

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

// The fallback must still work when the shader directory is missing.
constexpr std::string_view errorVertexShaderSource = R"glsl(
uniform mat4 MVPMatrix;
layout(location = 0) in vec4 in_Position;
void main(void)
{
    gl_Position = MVPMatrix * in_Position;
}
)glsl"sv;

constexpr std::string_view errorFragmentShaderSource = R"glsl(
layout(location = 0) out vec4 fragColor;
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

std::string
LightProperty(unsigned int i, std::string_view property)
{
    return fmt::format("light_{}[{}]", property, i);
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


GLProgram
CreateErrorProgram(GLShaderStatus& status)
{
    auto builder = GLProgramBuilder::create(status);
    if (status != GLShaderStatus::OK)
        return GLProgram{};

    if (auto vs = GLVertexShader::create(fmt::format("{}{}{}\n",
                                                     VersionHeader,
                                                     CommonHeader,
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

    if (auto fs = GLFragmentShader::create(fmt::format("{}{}{}\n",
                                                       VersionHeader,
                                                       CommonHeader,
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


std::string_view
shaderName(LightingModel model)
{
    switch (model)
    {
    case LightingModel::RingIllumModel: return "rings"sv;
    case LightingModel::AtmosphereModel: return "atmosphere"sv;
    case LightingModel::EmissiveModel: return "emissive"sv;
    case LightingModel::ParticleModel: return "particle"sv;
    default: return "surface"sv;
    }
}

std::string
shaderDefines(const ShaderProperties& props, bool fisheyeEnabled)
{
    std::string result;
    auto define = [&](std::string_view name, bool enabled)
    {
        if (enabled)
            fmt::format_to(std::back_inserter(result), "#define {}\n", name);
    };
    auto number = [&](std::string_view name, unsigned int value)
    {
        fmt::format_to(std::back_inserter(result), "#define {} {}\n", name, value);
    };

    define("FISHEYE_PROJECTION", fisheyeEnabled && props.fishEyeOverride != FisheyeOverrideMode::Disabled);
    define("CAMERA_EXPOSURE", props.applyCameraExposure && props.effects != LightingEffects::AtmosphereTransmission);
    define("RINGS", props.lightModel == LightingModel::RingIllumModel);
    define("ATMOSPHERE", props.lightModel == LightingModel::AtmosphereModel);
    define("GLTF", props.lightModel == LightingModel::GltfModel);
    define("PARTICLE_DIFFUSE", props.lightModel == LightingModel::ParticleDiffuseModel);
    define("STAR", props.lightModel == LightingModel::StarModel);
    define("UNLIT", props.lightModel == LightingModel::UnlitModel);
    define("LUNAR_LAMBERT", util::is_set(props.lightModel, LightingModel::LunarLambertModel));
    define("CLOUD_LIGHTING", props.effects == LightingEffects::CloudLighting);
    define("TRANSMISSION_ONLY", props.effects == LightingEffects::AtmosphereTransmission);
    define("DUAL_SOURCE", props.effects == LightingEffects::AtmosphereDualSource);
    define("CALIBRATED_EMISSION", props.effects == LightingEffects::CalibratedEmission);
    define("SURFACE_EMISSION", props.effects == LightingEffects::SurfaceEmission);
    define("SURFACE_PSF", props.effects == LightingEffects::SurfacePsf);

    define("DIFFUSE_TEXTURE", util::is_set(props.texUsage, TexUsage::DiffuseTexture));
    define("NORMAL_TEXTURE", util::is_set(props.texUsage, TexUsage::NormalTexture));
    define("COMPRESSED_NORMAL_TEXTURE", util::is_set(props.texUsage, TexUsage::CompressedNormalTexture));
    define("SPECULAR_TEXTURE", util::is_set(props.texUsage, TexUsage::SpecularTexture));
    define("SPECULAR_IN_DIFFUSE_ALPHA", util::is_set(props.texUsage, TexUsage::SpecularInDiffuseAlpha));
    define("NIGHT_TEXTURE", util::is_set(props.texUsage, TexUsage::NightTexture));
    define("EMISSIVE_TEXTURE", util::is_set(props.texUsage, TexUsage::EmissiveTexture));
    define("OVERLAY_TEXTURE", util::is_set(props.texUsage, TexUsage::OverlayTexture));
    define("GROUND_ALBEDO_TEXTURE", util::is_set(props.texUsage, TexUsage::GroundAlbedoTexture));
    define("VERTEX_COLORS", util::is_set(props.texUsage, TexUsage::VertexColors));
    define("POINT_SPRITE", util::is_set(props.texUsage, TexUsage::PointSprite));
    define("STATIC_POINT_SIZE", util::is_set(props.texUsage, TexUsage::StaticPointSize));
    define("LINE_AS_TRIANGLES", util::is_set(props.texUsage, TexUsage::LineAsTriangles));
    define("SCREEN_RING", util::is_set(props.texUsage, TexUsage::ScreenRing));
    define("CLIP_FAR_PLANE", util::is_set(props.texUsage, TexUsage::ClipFarPlane));
    define("TERRAIN", util::is_set(props.texUsage, TexUsage::Terrain));
    define("REGION_SURFACE", util::is_set(props.texUsage, TexUsage::RegionSurface));
    define("REGION_NORMAL", util::is_set(props.texUsage, TexUsage::RegionNormal));
    define("REGION_ALBEDO", util::is_set(props.texUsage, TexUsage::RegionAlbedo));
    define("SCATTERING", util::is_set(props.texUsage, TexUsage::Scattering));
    define("TERRAIN_SCATTERING", util::is_set(props.texUsage, TexUsage::TerrainScattering));
    define("MESH_SCATTERING", util::is_set(props.texUsage, TexUsage::MeshScattering));
    define("SCATTERING_FALLBACK", util::is_set(props.texUsage, TexUsage::ScatteringFallback));

    define("ANIMATED_MESH", props.animatedMesh);
    define("REGIONAL_SLOPES", props.regionalSlopes);
    define("DERIVE_NORMALS", props.derivesTerrainNormals());
    define("GROUND_BOUNCE", util::is_set(props.texUsage, GroundMaps));
    define("POINT_SIZE", props.usePointSize());
    define("SPECULAR", props.hasSpecular());
    define("VIEW_DEPENDENT", props.isViewDependent());
    define("NORMALIZED_POSITION", needsNormalizedPosition(props));
    define("INDIRECT_LIGHT", usesIndirectLight(props) && props.effects != LightingEffects::CloudLighting);
    define("ATMOSPHERIC_LIGHTING", usesAtmosphericLighting(props));
    define("SEPARATE_HEIGHTS", props.separateRayleighMieScaleHeights);
    define("MULTIPLE_SCATTERING", props.multipleScattering);
    define("DISPLACED_ATMOSPHERE", usesDisplacedAtmosphere(props));
    define("NEEDS_TRANSMISSION", needsTransmission(props));
    define("SOLAR_LUT_ONLY", usesSolarLutOnly(props));
    define("EXTEND_BELOW_DATUM", needsTransmission(props) &&
                                (!usesSolarLutOnly(props) || props.lightModel == LightingModel::AtmosphereModel));
    define("PLANETSHINE", usesPlanetshine(props));
    number("SCATTER_LUT_SIZE", celestia::engine::ScatterLutSize);

    auto textures = props.texUsage & TransformableTexturesMask;
    define("TEXTURED", textures != TexUsage::None);
    unsigned int transforms = 0;
    if (props.hasTextureCoordTransform())
    {
        transforms = std::popcount(static_cast<std::underlying_type_t<TexUsage>>(textures));
        if (util::is_set(props.texUsage, TexUsage::CloudShadowTexture))
            ++transforms;
    }
    number("NUM_TRANSFORMS", transforms);
    number("NUM_LIGHTS", props.nLights);
    define("SHADOW_MAP", props.hasShadowMap());
    define("TERRAIN_SHADOWS", props.hasSelfShadows());
    unsigned int eclipses = 0;
    unsigned int rings = 0;
    unsigned int clouds = 0;
    unsigned int terrain = 0;
    for (unsigned int i = 0; i < MaxShaderLights; ++i)
    {
        unsigned int count = i < props.nLights ? props.getEclipseShadowCountForLight(i) : 0;
        number(fmt::format("ECLIPSES_{}", i), count);
        eclipses += count;
        if (props.hasRingShadowForLight(i))
            rings |= 1u << i;
        if (props.hasCloudShadowForLight(i))
            clouds |= 1u << i;
        if (props.hasSelfShadowForLight(i))
            terrain |= 1u << i;
    }
    number("NUM_ECLIPSES", eclipses);
    number("ECLIPSE_PROFILE_SIZE", celestia::engine::EclipseProfileSize);
    number("RING_MASK", rings);
    number("CLOUD_MASK", clouds);
    number("TERRAIN_MASK", terrain);
    return result;
}

std::shared_ptr<CelestiaGLProgram>
compileProgram(std::string_view vsSrc, std::string_view fsSrc, const ShaderProperties* props = nullptr)
{
    GLShaderStatus status = GLShaderStatus::OK;
    auto vs = GLVertexShader::create(vsSrc, status);
    auto fs = GLFragmentShader::create(fsSrc, status);
    GLProgram program;
    if (vs.isValid() && fs.isValid())
    {
        auto builder = GLProgramBuilder::create(status);
        if (status == GLShaderStatus::OK)
        {
            builder.attach(std::move(vs));
            builder.attach(std::move(fs));
            if (props != nullptr && props->effects == LightingEffects::AtmosphereDualSource)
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

#if defined(_DEBUG) || defined(DEBUG)
    constexpr bool dumpAllShaders = true;
#else
    constexpr bool dumpAllShaders = false;
#endif
    if (g_shaderLogFile != nullptr && (dumpAllShaders || status != GLShaderStatus::OK))
    {
        *g_shaderLogFile << "Vertex shader source:\n";
        DumpShaderSource(*g_shaderLogFile, vsSrc);
        *g_shaderLogFile << "\nFragment shader source:\n";
        DumpShaderSource(*g_shaderLogFile, fsSrc);
        *g_shaderLogFile << '\n';
    }

    if (status != GLShaderStatus::OK)
        return nullptr;

    if (props != nullptr)
        return std::make_shared<CelestiaGLProgram>(std::move(program), *props);
    return std::make_shared<CelestiaGLProgram>(std::move(program));
}

} // end unnamed namespace

std::string_view
ShaderManager::loadSource(const std::string& name)
{
    // Expand quoted includes before GLSL preprocessing. All files live directly
    // in the shader directory. An empty entry marks a file being expanded.
    auto [it, inserted] = m_sources.try_emplace(name);
    auto& cached = it->second;
    if (!inserted)
    {
        if (cached.empty())
            GetLogger()->error("Circular shader include: {}.\n", name);
        return cached;
    }

    auto path = ShaderDirectory / util::U8Path(name);
    std::ifstream in(path);
    if (!in)
    {
        GetLogger()->error("Failed to open {}.\n", path);
        m_sources.erase(name);
        return {};
    }

    std::string expanded;
    std::string line;
    constexpr auto directive = "#include"sv;
    while (std::getline(in, line))
    {
        auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, directive.size(), directive) != 0)
        {
            expanded.append(line).push_back('\n');
            continue;
        }

        auto start = line.find_first_not_of(" \t", first + directive.size());
        auto close = line.find_last_not_of(" \t\r");
        if (start >= close || line[start] != '"' || line[close] != '"')
        {
            GetLogger()->error("Invalid shader include in {}: {}\n", name, line);
            m_sources.erase(name);
            return {};
        }
        auto file = line.substr(start + 1, close - start - 1);
        if (!file.ends_with(".glsl"sv) || file.find_first_of("/\\:\"") != std::string::npos)
        {
            GetLogger()->error("Invalid shader include in {}: {}\n", name, file);
            m_sources.erase(name);
            return {};
        }
        auto included = loadSource(file);
        if (included.empty())
        {
            GetLogger()->error("Cannot include {} from {}.\n", file, name);
            m_sources.erase(name);
            return {};
        }
        expanded.append(included);
    }
    if (!in.eof() || in.bad() || expanded.empty())
    {
        GetLogger()->error("Failed to read {}.\n", path);
        m_sources.erase(name);
        return {};
    }
    cached = std::move(expanded);
    return cached;
}

std::shared_ptr<CelestiaGLProgram>
ShaderManager::loadShader(const ShaderProperties& props)
{
    auto name = shaderName(props.lightModel);
    auto vs = loadSource(fmt::format("{}_vert.glsl", name));
    auto fs = loadSource(fmt::format("{}_frag.glsl", name));
    auto projection = loadSource("projection.glsl");
    auto fragment = loadSource("fragment.glsl");
    if (vs.empty() || fs.empty() || projection.empty() || fragment.empty())
        return nullptr;

    auto version = surfaceShaderVersion(props);
    auto defines = shaderDefines(props, m_fisheyeEnabled);
    std::string_view extension;
#ifdef GL_ES
    if (props.effects == LightingEffects::AtmosphereDualSource)
        extension = "#extension GL_EXT_blend_func_extended : require\n"sv;
#endif
    return compileProgram(fmt::format("{}{}{}{}{}", version, CommonHeader, defines, projection, vs),
                          fmt::format("{}{}{}{}{}{}", version, extension, CommonHeader, defines, fragment, fs),
                          &props);
}

bool
ShaderProperties::usesShadows() const
{
    return shadowCounts != ShadowMask::None;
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
           hasCloudShadowForLight(light);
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
    if (g_shaderLogFile == nullptr)
#ifdef _WIN32
        g_shaderLogFile = new std::ofstream("shaders.log");
#else
        g_shaderLogFile = new std::ofstream("/tmp/celestia-shaders.log");
#endif
}

CelestiaGLProgram*
ShaderManager::getShader(const ShaderProperties& props)
{
    auto [it, inserted] = m_dynamicShaders.try_emplace(props);
    if (inserted)
    {
        it->second = loadShader(props);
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
    auto vs = loadSource(fmt::format("{}_vert.glsl", vertexName));
    auto fs = loadSource(fmt::format("{}_frag.glsl", name));
    auto projection = loadSource("projection.glsl");
    auto fragment = loadSource("fragment.glsl");
    if (vs.empty() || fs.empty() || projection.empty() || fragment.empty())
        return nullptr;

    auto options = props.options;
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
        m_fisheyeEnabled ? "#define FISHEYE_PROJECTION\n"sv : ""sv;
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
    std::string vsSrc = fmt::format("{}{}{}{}{}{}{}\n", version, CommonHeader, billboardDefine, fisheyeDefine, calibratedDefine, projection, vs);
    std::string_view transparentDefine =
        util::is_set(options, StaticShaderOptions::TransparentBackground) ? "#define TRANSPARENT_BACKGROUND\n"sv : ""sv;
    std::string fsSrc = fmt::format("{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}\n", version, CommonHeader, calibratedDefine, fragment, toneMapDefine, toneMapCurveDefine, billboardDefine, fisheyeDefine, convertToSRGBDefine, preserveDepthDefine, surfaceBrightnessDefine, bloomDefine, bloomPrefilterDefine, bloomCoarseDefine, singleSampleDiskDefine, transparentDefine, fs);

    auto result = compileProgram(vsSrc, fsSrc);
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
        auto program = CreateErrorProgram(status);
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
    unsigned int eclipse = 0;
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
            ringShadowLOD[i] = floatParam(fmt::format("ringShadowLOD[{}]", i).c_str());
        for (unsigned int j = 0; j < props.getEclipseShadowCountForLight(i); ++j, ++eclipse)
        {
            auto& shadow = shadows[i][j];
            shadow.texGenS = vec4Param(fmt::format("shadowTexGenS[{}]", eclipse).c_str());
            shadow.texGenT = vec4Param(fmt::format("shadowTexGenT[{}]", eclipse).c_str());
            shadow.falloff = floatParam(fmt::format("shadowFalloff[{}]", eclipse).c_str());
            shadow.maxDepth = floatParam(fmt::format("shadowMaxDepth[{}]", eclipse).c_str());
            shadow.geometry = vec4Param(fmt::format("shadowGeometry[{}]", eclipse).c_str());
            shadow.sourceRadius = vec4Param(fmt::format("shadowSourceRadius[{}]", eclipse).c_str());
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
