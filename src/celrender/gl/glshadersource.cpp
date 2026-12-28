// glshadersource.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <celengine/shadersource.h>

#include <bit>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <fmt/format.h>

#include <celrender/gl/device.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celengine/eclipse.h>
#include <celengine/multiscattering.h>
#include <celengine/shadermanager.h>

using celestia::util::GetLogger;
using namespace std::string_view_literals;
namespace util = celestia::util;

namespace
{
class GLSLSourceProvider final : public ShaderSourceProvider
{
public:
    Sources load(const ShaderProperties&, bool fisheye) override;
    Sources load(StaticShaderProperties, std::string_view name, bool fisheye) override;
    Sources error() const override;
    std::string terrainCompute(bool) override { return std::string(loadSource("terrain_compute.glsl")); }

private:
    std::string_view loadSource(const std::string& name);
    std::unordered_map<std::string, std::string> m_sources;
};

constexpr TexUsage TransformableTexturesMask = TexUsage::DiffuseTexture
                                             | TexUsage::SpecularTexture
                                             | TexUsage::NormalTexture
                                             | TexUsage::NightTexture
                                             | TexUsage::EmissiveTexture
                                             | TexUsage::OverlayTexture
                                             | TexUsage::GroundAlbedoTexture;

const std::filesystem::path ShaderDirectory{ "shaders" };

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
    define("ATMOSPHERIC_LIGHTING", props.usesAtmosphericLighting());
    define("SEPARATE_HEIGHTS", props.separateRayleighMieScaleHeights);
    define("MULTIPLE_SCATTERING", props.multipleScattering);
    define("DISPLACED_ATMOSPHERE", props.usesDisplacedAtmosphere());
    define("NEEDS_TRANSMISSION", props.needsTransmission());
    define("SOLAR_LUT_ONLY", props.usesSolarLutOnly());
    define("EXTEND_BELOW_DATUM", props.extendsBelowDatum());
    define("PLANETSHINE", props.usesPlanetshine());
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
    define("LOCAL_SHADOW", props.hasLocalShadowMap());
    define("LOCAL_MESH_RECEIVER", props.hasLocalShadowMap() && props.isLitMesh());
    define("TERRAIN_SHADOWS", props.hasSelfShadows());
    define("STORED_HORIZONS", props.storedHorizons);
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

std::string_view
GLSLSourceProvider::loadSource(const std::string& name)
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

ShaderSourceProvider::Sources
GLSLSourceProvider::load(const ShaderProperties& props, bool fisheye)
{
    auto name = shaderName(props.lightModel);
    auto vs = loadSource(fmt::format("{}_vert.glsl", name));
    auto fs = loadSource(fmt::format("{}_frag.glsl", name));
    auto projection = loadSource("projection.glsl");
    auto fragment = loadSource("fragment.glsl");
    if (vs.empty() || fs.empty() || projection.empty() || fragment.empty())
        return {};

    auto defines = shaderDefines(props, fisheye);
    return { fmt::format("{}{}{}", defines, projection, vs),
             fmt::format("{}{}{}", defines, fragment, fs) };
}

ShaderSourceProvider::Sources
GLSLSourceProvider::load(StaticShaderProperties props, std::string_view name, bool fisheye)
{
    auto vertexName = props.isExposure() ? "exposure"sv : name;
    auto vs = loadSource(fmt::format("{}_vert.glsl", vertexName));
    auto fs = loadSource(fmt::format("{}_frag.glsl", name));
    auto projection = loadSource("projection.glsl");
    auto fragment = loadSource("fragment.glsl");
    if (vs.empty() || fs.empty() || projection.empty() || fragment.empty())
        return {};

    auto options = props.options;
    std::string_view billboardDefine =
        util::is_set(options, StaticShaderOptions::Billboard) ? "#define BILLBOARD\n"sv : ""sv;
    std::string_view fisheyeDefine =
        fisheye ? "#define FISHEYE_PROJECTION\n"sv : ""sv;
    std::string_view convertToSRGBDefine =
        util::is_set(options, StaticShaderOptions::ConvertToSRGB) ? "#define CONVERT_TO_SRGB\n"sv : ""sv;
    std::string_view preserveDepthDefine =
        util::is_set(options, StaticShaderOptions::PreserveDepth) ? "#define PRESERVE_DEPTH\n"sv : ""sv;
    bool multisampleDepth = util::is_set(options, StaticShaderOptions::MultisampleDepth);
    if (multisampleDepth)
    {
        if (fs.find("MULTISAMPLE_DEPTH") == std::string_view::npos)
            return {};
        preserveDepthDefine = "#define PRESERVE_DEPTH\n#define MULTISAMPLE_DEPTH\n"sv;
    }
    std::string_view surfaceBrightnessDefine =
        util::is_set(options, StaticShaderOptions::SurfaceBrightness) ? "#define SURFACE_BRIGHTNESS\n"sv : ""sv;
    std::string_view toneMapDefine =
        util::is_set(options, StaticShaderOptions::ToneMap) ? "#define TONE_MAP\n"sv : ""sv;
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
    if (props.shader == StaticShader::Crosshair)
    {
        auto block = loadSource("crosshair.glsl");
        if (block.empty())
            return {};
        return { fmt::format("{}{}", block, vs),
                 fmt::format("{}{}{}{}", preserveDepthDefine, block, fragment, fs) };
    }
    if (props.shader == StaticShader::GalaxyVolume)
    {
        auto block = loadSource("galaxyvolume.glsl");
        if (block.empty())
            return {};
        // Let the compiler discard ray marching and cluster work for cached fields.
        auto mode = util::is_set(options, StaticShaderOptions::GalaxyComposite)
                        ? "#define GALAXY_COMPOSITE\n#define renderMode 3\n"sv : ""sv;
        return { fmt::format("{}{}{}{}{}", fisheyeDefine, block, mode, projection, vs),
                 fmt::format("{}{}{}{}{}{}{}{}", fragment, fisheyeDefine, convertToSRGBDefine,
                             surfaceBrightnessDefine, singleSampleDiskDefine, block, mode, fs) };
    }
    if (props.shader == StaticShader::Galaxy || props.shader == StaticShader::SelPointer ||
        props.shader == StaticShader::Tidal || props.shader == StaticShader::Globular ||
        props.shader == StaticShader::SurfacePsf)
    {
        auto block = loadSource(fmt::format("{}.glsl", name));
        if (block.empty())
            return {};
        return { fmt::format("{}{}{}{}{}", calibratedDefine, fisheyeDefine, block, projection, vs),
                 fmt::format("{}{}{}{}{}", calibratedDefine, fisheyeDefine, block, fragment, fs) };
    }
    if (props.shader == StaticShader::SkyLine)
    {
        auto block = loadSource("skyline.glsl");
        if (block.empty())
            return {};
        auto triangles = util::is_set(options, StaticShaderOptions::LineAsTriangles) ? "#define LINE_AS_TRIANGLES\n"sv : ""sv;
        auto colors = util::is_set(options, StaticShaderOptions::Orbit) ? "#define VERTEX_COLORS\n"sv : ""sv;
        return { fmt::format("{}{}{}{}{}{}", colors, triangles, fisheyeDefine, block, projection, vs),
                 fmt::format("{}{}{}{}", colors, triangles, fragment, fs) };
    }
    std::string_view star;
    if (props.shader == StaticShader::Star || props.shader == StaticShader::PsfStarPoint ||
        props.shader == StaticShader::PsfStarGlow)
    {
        star = loadSource(props.shader == StaticShader::Star ? "star.glsl" : "psfstar.glsl");
        if (star.empty())
            return {};
    }
    std::string vsSrc = fmt::format("{}{}{}{}{}{}\n", billboardDefine, fisheyeDefine, calibratedDefine, star, projection, vs);
    std::string fsSrc = fmt::format("{}{}{}{}{}{}{}{}{}{}{}{}{}\n", calibratedDefine, fragment, billboardDefine, fisheyeDefine, convertToSRGBDefine, preserveDepthDefine, surfaceBrightnessDefine, toneMapDefine, bloomDefine, bloomPrefilterDefine, bloomCoarseDefine, singleSampleDiskDefine, fs);

    return { std::move(vsSrc), std::move(fsSrc) };
}

ShaderSourceProvider::Sources
GLSLSourceProvider::error() const
{
    return { std::string(errorVertexShaderSource), std::string(errorFragmentShaderSource) };
}

} // namespace

std::unique_ptr<ShaderSourceProvider>
celestia::gl::Device::createShaderSourceProvider()
{
    return std::make_unique<GLSLSourceProvider>();
}
