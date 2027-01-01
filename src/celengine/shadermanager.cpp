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
#include "render.h"
#include "gltfmaterial.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>

#include <boost/container_hash/hash.hpp>

#include <fmt/format.h>

#include <celrender/cometrenderer.h>
#include <celrender/device.h>
#include <celrender/galaxyrenderer.h>
#include <celrender/galaxyvolumerenderer.h>
#include <celrender/globularrenderer.h>
#include <celrender/skylinerenderer.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celutil/flag.h>
#include "atmosphere.h"
#include "autoexposure.h"
#include "bloom.h"
#include "meshpass.h"
#include "surfaceparams.h"
#include "surfacepsf.h"
#include "pointstarvertexbuffer.h"
#include "psfstarvertexbuffer.h"
#include "annotationtext.h"
#include "overlayrenderer.h"
#include "selectionpointer.h"
#include "viewporteffect.h"
#include "body.h"
#include "eclipse.h"
#include "lightenv.h"
#include "multiscattering.h"

namespace gpu = celestia::gpu;
namespace util = celestia::util;

std::ostream* g_shaderLogFile = nullptr;

namespace
{
struct StaticShaderInfo
{
    std::string_view name;
    std::span<const gpu::TextureBinding> textures;
};

// MSVC can leave nested initializer_list backing arrays zero-filled.
constexpr gpu::TextureBinding DepthTextures[]{ { "baseMap", 0 } };
constexpr gpu::TextureBinding TextTextures[]{ { "atlasTex", 0 }, { "depthTex", 1 } };
constexpr gpu::TextureBinding ExposureTextures[]{ { "tex", 0 } };

constexpr StaticShaderInfo StaticShaders[]{
    { "comet", {} },
    { "crosshair", {} },
    { "depth", DepthTextures },
    { "galaxy", {} },
    { "globular", {} },
    { "psfstarglow", {} },
    { "psfstarpoint", {} },
    { "srgb", {} },
    { "selpointer", {} },
    { "skyline", {} },
    { "star", {} },
    { "text", TextTextures },
    { "tidal", {} },
    { "exposuresample", ExposureTextures },
    { "exposurehistogram", ExposureTextures },
    { "exposurereduce", ExposureTextures },
    { "exposuretarget", ExposureTextures },
    { "bloomdownsample", {} },
    { "bloomupsample", {} },
    { "bloomglare", {} },
    { "galaxyvolume", {} },
    { "surfacepsf", {} },
    { "overlay", {} },
    { "scriptoverlay", {} },
    { "terrain_depth", {} },
};

static_assert(std::size(StaticShaders) == static_cast<std::size_t>(StaticShader::_Count));

constexpr bool isBloomShader(StaticShader shader)
{
    return shader == StaticShader::BloomDownsample || shader == StaticShader::BloomUpsample ||
           shader == StaticShader::BloomGlare;
}

constexpr unsigned int ShadowBitsPerLight = 8;

std::string
LightProperty(unsigned int i, std::string_view property)
{
    return fmt::format("light_{}[{}]", property, i);
}

std::shared_ptr<CelestiaGLProgram>
compileProgram(gpu::Device& device, const ShaderSourceProvider::Sources& stages,
               gpu::ShaderProgram::Features features = {}, const ShaderProperties* props = nullptr,
               StaticShaderProperties variant = { StaticShader::_Count, StaticShaderOptions::None })
{
    static constexpr gpu::ShaderProgram::FragmentOutput atmosphereOutputs[] = {
        { 0, 0, "fragColor" },
        { 0, 1, "atmosphereTransmission" },
    };
    if (stages.vertex.empty() || stages.fragment.empty())
        return nullptr;
    gpu::ShaderProgram::Sources sources{ stages.vertex, stages.fragment };
    sources.sceneLight = stages.sceneLight;
    std::array<gpu::ShaderProgram::TextureSampler, 16> surfaceTextures;
    const auto shader = variant.shader;
    if (props && props->lightModel == LightingModel::RingIllumModel && device.requiresExplicitPasses())
    {
        using Params = celestia::engine::RingParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "diffTex", 0, 1 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = { { Params::Slot, "Ring", sizeof(Params) } };
        if (util::is_set(props->texUsage, TexUsage::DiffuseTexture))
            sources.textureSamplers = textures;
        sources.uniformBlocks = blocks;
    }
    else if (props && (props->lightModel == LightingModel::EmissiveModel ||
                       (props->lightModel == LightingModel::UnlitModel && props->texUsage == TexUsage::VertexColors)) &&
             device.requiresExplicitPasses())
    {
        using Params = celestia::engine::EmissiveParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "diffTex", 0, 3 }, { "emissiveTex", 1, 4 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Emissive", sizeof(Params) },
        };
        const bool diffuse = util::is_set(props->texUsage, TexUsage::DiffuseTexture);
        const bool emission = util::is_set(props->texUsage, TexUsage::EmissiveTexture);
        sources.textureSamplers = std::span{ textures }.first(unsigned(diffuse) + unsigned(emission));
        sources.uniformBlocks = blocks;
    }
    else if (props && (props->hasTextureCoordTransform() || props->isLitMesh() || props->lightModel == LightingModel::AtmosphereModel) &&
             device.requiresExplicitPasses())
    {
        using Params = celestia::engine::SurfaceParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = {
            { "tex0", 0, 7 }, { "tex1", 1, 8 }, { "tex2", 2, 9 },
            { "tex3", 3, 10 }, { "tex4", 4, 11 }, { "tex5", 5, 12 },
            { "tex6", 6, 13 },
        };
        static_assert(std::size(textures) == SurfaceMaps.size() + 1);
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Surface", Params::size(0) },
            { Params::Slot, "Surface", Params::size(1) },
            { Params::Slot, "Surface", Params::size(2) },
            { Params::Slot, "Surface", Params::size(3) },
            { Params::Slot, "Surface", Params::size(4) },
        };
        const auto count = std::count_if(SurfaceMaps.begin(), SurfaceMaps.end(),
                                         [&](auto map) { return util::is_set(props->texUsage, map); });
        std::size_t n = count + std::popcount(props->gltfMaps) + util::is_set(props->texUsage, TexUsage::CloudShadowTexture) +
                        util::is_set(props->texUsage, TexUsage::GroundAlbedoTexture);
        std::copy_n(textures, n, surfaceTextures.begin());
        if (props->multipleScattering)
            surfaceTextures[n++] = { "multipleScatteringTex", Params::ScatteringSlot, 18 };
        if (util::is_set(props->texUsage, TexUsage::RingShadowTexture))
            surfaceTextures[n++] = { "ringTex", Params::RingSlot, 20 };
        if (util::is_set(props->texUsage, TexUsage::Terrain))
        {
            surfaceTextures[n++] = { "heightMap", Params::HeightSlot, 22 };
            surfaceTextures[n++] = { "heightDetail", Params::DetailSlot, 24 };
            surfaceTextures[n++] = { "heightFallback", Params::ParentSlot, 26 };
            if (props->storedHorizons)
                surfaceTextures[n++] = { "horizons", Params::HorizonSlot, 34, false, true };
            constexpr std::array names{ "regionTex0", "regionTex1", "regionTex2" };
            for (unsigned int i = 0; i < RegionMaps.size(); ++i)
                if (util::is_set(props->texUsage, RegionMaps[i]))
                    surfaceTextures[n++] = { names[i], Params::RegionSlot + 2 * i, Params::RegionSlot + 2 * i + 1 };
        }
        sources.textureSamplers = std::span{ surfaceTextures }.first(n);
        sources.uniformBlocks = std::span{ blocks }.subspan(props->surfaceLayout(), 1);
        if (props->hasEclipseShadows())
            sources.dataTexture = { "eclipseProfileTex", celestia::engine::EclipseTextureUnit };
    }
    if (shader == StaticShader::Depth && device.requiresExplicitPasses())
    {
        using Params = celestia::engine::ShadowParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = { { Params::Slot, "Depth", sizeof(Params) } };
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "baseMap", 0, 1 } };
        sources.uniformBlocks = blocks;
        if (util::is_set(variant.options, StaticShaderOptions::BaseMap))
            sources.textureSamplers = textures;
    }
    if (shader == StaticShader::TerrainDepth)
    {
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = { { 0, "TerrainDepth", 176 } };
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = {
            { "heightMap", 21, 22 }, { "heightDetail", 23, 24 }, { "heightFallback", 25, 26 },
        };
        static constexpr gpu::ShaderProgram::TextureSampler legacy[] = {
            { "heightMap", 1, 2 }, { "heightDetail", 3, 4 }, { "heightFallback", 5, 6 },
        };
        sources.uniformBlocks = blocks;
        sources.textureSamplers = device.requiresExplicitPasses() ? std::span{ textures } : std::span{ legacy };
    }
    if (shader == StaticShader::Overlay || shader == StaticShader::ScriptOverlay)
    {
        using Params = celestia::engine::OverlayParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = { { Params::Slot, "Overlay", sizeof(Params) } };
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "image", 0, 2 } };
        if (shader == StaticShader::Overlay)
            sources.uniformBlocks = blocks;
        if (util::is_set(variant.options, StaticShaderOptions::BaseMap))
            sources.textureSamplers = textures;
    }
    if (shader == StaticShader::Text && device.requiresExplicitPasses())
    {
        using Params = celestia::engine::AnnotationTextParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "atlasTex", 0, 2 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "AnnotationText", sizeof(Params) },
        };
        sources.textureSamplers = textures;
        sources.uniformBlocks = blocks;
        if (util::is_set(variant.options, StaticShaderOptions::PreserveDepth))
            sources.depthTexture = { "depthTex", 5 };
    }
    if (shader == StaticShader::Crosshair)
    {
        using Params = celestia::engine::CrosshairParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Crosshair", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
        if (features.multisampleDepth || util::is_set(variant.options, StaticShaderOptions::PreserveDepth))
            sources.depthTexture = { "depthTex", 5 };
    }
    if (shader == StaticShader::SurfacePsf)
    {
        using Params = celestia::engine::SurfacePsfParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = { { Params::Slot, "SurfacePsf", sizeof(Params) } };
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::SelPointer)
    {
        using Params = celestia::engine::SelectionPointerParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "SelectionPointer", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::Comet && device.requiresExplicitPasses())
    {
        using Params = celestia::render::CometParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Comet", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::SkyLine)
    {
        using Params = celestia::render::SkyLineParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "SkyLine", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
        if (util::is_set(variant.options, StaticShaderOptions::PreserveDepth))
            sources.depthTexture = { "depthTex", 5 };
    }
    if (shader == StaticShader::GalaxyVolume)
    {
        using Params = celestia::render::GalaxyVolumeParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = {
            { "galaxySurface", 1, 4 }, { "dustNoise", 2, 5, true }, { "galaxyVolume", 0, 6, true },
        };
        const bool composite = util::is_set(variant.options, StaticShaderOptions::GalaxyComposite);
        const bool disk = util::is_set(variant.options, StaticShaderOptions::SingleSampleDisk);
        sources.textureSamplers = std::span{ textures }.first(composite ? 1 : disk ? 2 : 3);
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "GalaxyVolume", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::Galaxy)
    {
        using Params = celestia::render::GalaxyParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "galaxyTex", 0, 3 }, { "colorTex", 1, 4 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Galaxy", sizeof(Params) },
        };
        sources.textureSamplers = textures;
        if (device.requiresExplicitPasses())
            sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::Tidal)
    {
        using Params = celestia::render::TidalParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "colorTex", 0, 3 }, { "tidalTex", 1, 4 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Tidal", sizeof(Params) },
        };
        if (!util::is_set(variant.options, StaticShaderOptions::CalibratedLighting))
            sources.textureSamplers = textures;
        if (device.requiresExplicitPasses())
            sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::Globular)
    {
        using Params = celestia::render::GlobularParams;
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "colorTex", 0, 3 }, { "starTex", 1, 4 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "Globular", sizeof(Params) },
        };
        const bool calibrated = util::is_set(variant.options, StaticShaderOptions::CalibratedLighting);
        sources.textureSamplers = std::span{ textures }.first(calibrated ? 1 : 2);
        if (device.requiresExplicitPasses())
            sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::Star)
    {
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "starTex", 0, 2 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { StarParams::Slot, "Star", sizeof(StarParams) },
        };
        sources.textureSamplers = textures;
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::PsfStarPoint || shader == StaticShader::PsfStarGlow)
    {
        using Params = celestia::render::PsfStarParams;
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { Params::Slot, "PsfStar", sizeof(Params) },
        };
        sources.uniformBlocks = blocks;
    }
    if (shader == StaticShader::sRGB)
    {
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "scene", 0, 3 }, { "bloom", 2, 4 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { DisplayParams::Slot, "Display", sizeof(DisplayParams) },
        };
        sources.textureSamplers = std::span{ textures }.first(util::is_set(variant.options, StaticShaderOptions::Bloom) ? 2 : 1);
        if (util::is_set(variant.options, StaticShaderOptions::PreserveDepth))
            sources.depthTexture = { "depthTex", 5 };
        sources.uniformBlocks = blocks;
    }
    if (variant.isExposure())
    {
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "tex", 0, 2 } };
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { ExposureParams::Slot, "ExposureParams", sizeof(ExposureParams) },
        };
        sources.textureSamplers = textures;
        if (shader == StaticShader::ExposureHistogram || shader == StaticShader::ExposureTarget)
            sources.uniformBlocks = blocks;
    }
    if (isBloomShader(shader))
    {
        static constexpr gpu::ShaderProgram::TextureSampler textures[] = { { "tex", 0, 2 }, { "starburst", 3, 4 } };
        sources.textureSamplers = std::span{ textures }.first(shader == StaticShader::BloomGlare ? 2 : 1);
    }
    if (shader == StaticShader::BloomUpsample || shader == StaticShader::BloomGlare ||
        (shader == StaticShader::BloomDownsample && util::is_set(variant.options, StaticShaderOptions::BloomPrefilter)))
    {
        static constexpr gpu::ShaderProgram::UniformBlock blocks[] = {
            { BloomParams::Slot, "BloomParams", sizeof(BloomParams) },
        };
        sources.uniformBlocks = blocks;
    }
    gpu::ShaderProgram::UniformBlock meshBlock;
    if (props && (props->animatedMesh || props->hasShadowMap()) && device.requiresExplicitPasses() && !sources.uniformBlocks.empty())
    {
        meshBlock = sources.uniformBlocks.front();
        if (props->animatedMesh)
            meshBlock.size += sizeof(celestia::engine::NodeParams);
        if (props->hasShadowMap())
        {
            using Local = celestia::engine::LocalShadowParams;
            meshBlock.size += props->hasLocalShadowMap() ? sizeof(Local) : sizeof(Eigen::Matrix4f);
            sources.depthTexture = { "shadowMapTex0", props->hasLocalShadowMap() ? Local::DepthSlot : 21u };
            sources.compareDepth = true;
        }
        sources.uniformBlocks = std::span{ &meshBlock, 1 };
    }
    if (props != nullptr && props->effects == LightingEffects::AtmosphereDualSource)
        sources.outputs = atmosphereOutputs;
    auto program = device.createShaderProgram(sources, features);
    if (!program)
        return nullptr;

    if (props != nullptr)
        return std::make_shared<CelestiaGLProgram>(device, std::move(program), *props);
    return std::make_shared<CelestiaGLProgram>(device, std::move(program), shader);
}

} // end unnamed namespace

ShaderSourceProvider&
ShaderManager::sourceProvider()
{
    if (!m_sourceProvider)
        m_sourceProvider = m_renderer.device().createShaderSourceProvider();
    return *m_sourceProvider;
}

std::shared_ptr<CelestiaGLProgram>
ShaderManager::loadShader(const ShaderProperties& props)
{
    auto sources = sourceProvider().load(props);
    return compileProgram(m_renderer.device(), sources,
                          { .preferTextureGather = util::is_set(props.texUsage, TexUsage::Terrain) &&
                                                   props.hasSelfShadows() && !m_renderer.device().requiresExplicitPasses() },
                          &props);
}

bool
ShaderProperties::usesAtmosphericLighting() const
{
    return multipleScattering || util::is_set(texUsage, TexUsage::ScatteringFallback);
}

bool
ShaderProperties::usesDisplacedAtmosphere() const
{
    return util::is_set(texUsage, TexUsage::MeshScattering) ||
           (util::is_set(texUsage, TexUsage::Terrain) && usesAtmosphericLighting());
}

bool
ShaderProperties::usesSolarLutOnly() const
{
    return multipleScattering && !util::is_set(texUsage, TexUsage::BelowDatum | TexUsage::MeshScattering);
}

bool
ShaderProperties::extendsBelowDatum() const
{
    return util::is_set(texUsage, TexUsage::MeshScattering) ||
           (needsTransmission() && (!usesSolarLutOnly() || lightModel == LightingModel::AtmosphereModel));
}

bool
ShaderProperties::usesPlanetshine() const
{
    return util::is_set(texUsage, TexUsage::PlanetshineScattering);
}

bool
ShaderProperties::needsTransmission() const
{
    return usesAtmosphericLighting() ||
           (usesPlanetshine() && lightModel != LightingModel::AtmosphereModel);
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
    return hasShadowMap() && localShadow;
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
    boost::hash_combine(seed, props.lightModel);
    boost::hash_combine(seed, props.multipleScattering);
    boost::hash_combine(seed, props.dualScaleHeights);
    boost::hash_combine(seed, props.applyCameraExposure);
    boost::hash_combine(seed, props.animatedMesh);
    boost::hash_combine(seed, props.localShadow);
    boost::hash_combine(seed, props.gltfMaps);
    boost::hash_combine(seed, props.gltfSecondaryUV);
    boost::hash_combine(seed, props.defaultMeshUV);
    boost::hash_combine(seed, props.streamedTerrain);
    boost::hash_combine(seed, props.storedHorizons);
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

ShaderManager::ShaderManager(const Renderer& renderer) : m_renderer(renderer)
{
    if (g_shaderLogFile == nullptr)
#ifdef _WIN32
        g_shaderLogFile = new std::ofstream("shaders.log");
#else
        g_shaderLogFile = new std::ofstream("/tmp/celestia-shaders.log");
#endif
}

ShaderManager::~ShaderManager() = default;

const gpu::ComputePipeline*
ShaderManager::exposureCompute()
{
    if (m_exposureComputeAttempted)
        return m_exposureCompute.get();

    m_exposureComputeAttempted = true;
    auto& device = m_renderer.device();
    if (!device.supportsCompute())
        return nullptr;

    constexpr gpu::ComputeBufferBinding buffers[]{
        { ExposureParams::Slot, gpu::ComputeBufferBinding::Access::Uniform, sizeof(ExposureParams) },
    };
    constexpr gpu::ComputeTextureBinding textures[]{ { 0, 3 } };
    const auto source = sourceProvider().exposureCompute();
    if (!source.empty())
        m_exposureCompute = device.createComputePipeline({ source, buffers, textures, 2 });
    return m_exposureCompute.get();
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
            if (!props.hasLocalShadowMap())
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
        if (!it->second && !props.isExposure() && !isBloomShader(staticShader)
            && staticShader != StaticShader::GalaxyVolume && staticShader != StaticShader::SurfacePsf
            && staticShader != StaticShader::TerrainDepth
            && !util::is_set(options, StaticShaderOptions::MultisampleDepth))
            it->second = getErrorProgram();
    }

    return it->second.get();
}

std::shared_ptr<CelestiaGLProgram>
ShaderManager::loadShader(StaticShaderProperties props)
{
    auto name = StaticShaders[static_cast<std::size_t>(props.shader)].name;
    auto sources = sourceProvider().load(props, name);
    auto result = compileProgram(m_renderer.device(), sources,
                                 { .multisampleDepth = util::is_set(props.options, StaticShaderOptions::MultisampleDepth) },
                                 nullptr, props);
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
        m_errorProgram = compileProgram(m_renderer.device(), sourceProvider().error());
        if (!m_errorProgram && g_shaderLogFile != nullptr)
            *g_shaderLogFile << "Failed to create error shader!\n";
    }

    return m_errorProgram;
}

void ShaderManager::setCameraExposure(float exposure)
{
    if (m_cameraExposure == exposure)
        return;

    m_cameraExposure = exposure;
    if (m_renderer.device().requiresExplicitPasses())
        return;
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
    if (m_renderer.device().requiresExplicitPasses())
        return;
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

CelestiaGLProgram::CelestiaGLProgram(gpu::Device& device, std::unique_ptr<gpu::ShaderProgram> _program,
                                     const ShaderProperties& _props) :
    program(std::move(_program)),
    props(_props),
    eclipseTexture(device)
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

CelestiaGLProgram::CelestiaGLProgram(gpu::Device& device, std::unique_ptr<gpu::ShaderProgram> _program, StaticShader shader) :
    program(std::move(_program)),
    pendingSamplers(shader),
    eclipseTexture(device)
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
    program->use();
    updateParameters();
}

bool CelestiaGLProgram::bindPipeline(gpu::RenderPassEncoder& pass, const gpu::RenderPipeline& pipeline,
                                     const celestia::engine::EclipseTexture* profiles) const
{
    if (&pipeline.program != program.get() || !pass.setPipeline(pipeline))
        return false;
    updateParameters();
    return !props.hasEclipseShadows() || (profiles ? *profiles : eclipseTexture).bind(pass);
}

void CelestiaGLProgram::bindPipeline(gpu::PipelineStateCache& cache, const gpu::VertexObject& vertices,
                                     const gpu::RenderTarget& target, const gpu::PipelineState& state,
                                     bool transparentBackground) const
{
    cache.bind({ *program, vertices.layout(), target.layout(), state, transparentBackground });
    updateParameters();
}

void CelestiaGLProgram::updateParameters() const
{
    if (pendingSamplers != StaticShader::_Count)
    {
        // Loading a static shader must not change the active program.
        for (auto binding : StaticShaders[static_cast<std::size_t>(pendingSamplers)].textures)
            program->setTextureBinding(binding);
        pendingSamplers = StaticShader::_Count;
    }
    if (cameraExposureDirty)
    {
        cameraExposureParam.set(cameraExposure);
        cameraExposureDirty = false;
    }
    if (physicalLightScaleDirty)
    {
        physicalLightScaleParam.set(physicalLightScale);
        physicalLightScaleDirty = false;
    }
}

FloatShaderParameter
CelestiaGLProgram::floatParam(const char *paramName)
{
    return program->parameter<float>(paramName);
}

IntegerShaderParameter
CelestiaGLProgram::intParam(const char *paramName)
{
    return program->parameter<int>(paramName);
}

Vec2ShaderParameter
CelestiaGLProgram::vec2Param(const char *paramName)
{
    return program->parameter<Eigen::Vector2f>(paramName);
}

Vec3ShaderParameter
CelestiaGLProgram::vec3Param(const char *paramName)
{
    return program->parameter<Eigen::Vector3f>(paramName);
}

Vec4ShaderParameter
CelestiaGLProgram::vec4Param(const char *paramName)
{
    return program->parameter<Eigen::Vector4f>(paramName);
}

Mat3ShaderParameter
CelestiaGLProgram::mat3Param(const char *paramName)
{
    return program->parameter<Eigen::Matrix3f>(paramName);
}

Mat4ShaderParameter
CelestiaGLProgram::mat4Param(const char *paramName)
{
    return program->parameter<Eigen::Matrix4f>(paramName);
}

int
CelestiaGLProgram::attribIndex(const char *paramName) const
{
    return program->attribIndex(paramName);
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
    cameraExposureParam = floatParam("cameraExposure");
    physicalLightScaleParam = floatParam("physicalLightScale");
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
    if (props.dualScaleHeights)
        rayleighScaleHeight = floatParam("rayleighH");
    atmosphereRadius = vec3Param("atmosphereRadius");
    solidRadius = floatParam("solidRadius");
    modelUnitsPerRadius = vec3Param("modelUnitsPerRadius");
    atmosphereScale = mat3Param("atmosphereScale");
    atmosphereOrigin = vec3Param("atmosphereOrigin");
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
    program->use();
    if (props.hasEclipseShadows())
        program->setTextureBinding({ "eclipseProfileTex", celestia::engine::EclipseTextureUnit });

    if (props.lightModel == LightingModel::GltfModel)
        celestia::engine::initGltfSamplers(*program);

    unsigned int nSamplers = 0;

    if (util::is_set(props.texUsage, TexUsage::Terrain))
    {
        program->setTextureBinding({ "heightMap", 8 }); // after seven surface maps and ring
        heightRange = vec2Param("heightRange");
        terrainAxes = vec3Param("terrainAxes");
        terrainEye = vec3Param("terrainEye");
        program->setTextureBinding({ "heightDetail", 9 });
        program->setTextureBinding({ "heightFallback", 11 }); // unit 10 is the multiple-scattering LUT
        if (props.storedHorizons)
        {
            program->setTextureBinding({ "horizons", 13 });
            horizonStart = intParam("horizonStart");
        }
        for (unsigned i = 0; i < RegionMaps.size(); ++i)
        {
            if (!util::is_set(props.texUsage, RegionMaps[i]))
                continue;
            program->setTextureBinding({ fmt::format("regionTex{}", i).c_str(), RegionMapUnits[i] });
            regionTransforms[i] = vec4Param(fmt::format("regionTransform{}", i).c_str());
        }
        regionLoaded = vec3Param("regionLoaded");
        if (props.regionalSlopes)
            regionalBase = program->parameter<std::span<const int>>("regionalBase[0]");
        uncoveredColor = vec3Param("uncoveredColor");
        wideHeights = intParam("wideHeights");
        heightLevels = floatParam("heightLevels");
        heightTile = vec4Param("heightTile");
        heightWindowFade = floatParam("heightWindowFade");
        heightPages = intParam("heightPages");
    }

    auto add = [&](TexUsage usage, const char* name)
    {
        if (util::is_set(props.texUsage, usage))
            program->setTextureBinding({ name, nSamplers++ });
    };
    add(TexUsage::DiffuseTexture, "diffTex");
    add(TexUsage::NormalTexture, "normTex");
    add(TexUsage::SpecularTexture, "specTex");
    add(TexUsage::NightTexture, "nightTex");
    add(TexUsage::EmissiveTexture, "emissiveTex");
    add(TexUsage::OverlayTexture, "overlayTex");
    add(TexUsage::GroundAlbedoTexture, "groundAlbedoTex");
    add(TexUsage::CloudShadowTexture, "cloudShadowTex");
    add(TexUsage::RingShadowTexture, "ringTex");
    if (props.hasLocalShadowMap())
        program->setTextureBinding({ "shadowMapTex0", celestia::engine::LocalShadowParams::TextureUnit });
    else
        add(TexUsage::ShadowMapTexture, "shadowMapTex0");
    if (props.multipleScattering)
    {
        // Terrain reserves units 8 and 9 for its base and detail height maps.
        scatterUnit = util::is_set(props.texUsage, TexUsage::Terrain) ? 10u : nSamplers;
        program->setTextureBinding({ "multipleScatteringTex", scatterUnit });
    }
}

void
CelestiaGLProgram::bindLocalShadow(const gpu::RenderTarget& target, const celestia::engine::LocalShadowParams& params)
{
    target.bindShadowMap(params.TextureUnit);
    gpu::TextureSlot::restoreDefault();
    ShadowMatrix0 = params.matrix;
    floatParam("shadowMapSize") = static_cast<float>(target.height());
    vec4Param("localShadow") = params.nearAndScale;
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
                                      float textureCalibrationScale,
                                      celestia::engine::SurfaceParams* surface)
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

        Eigen::Vector3f tint = light.color.toVector3().cwiseProduct(light.atmosphericTint);
        const Eigen::Vector3f source = ls.calibrated ? Eigen::Vector3f(tint * (light.irradiance * ls.radianceScale)) : tint;
        lights.color[i] = source;
        // Multiple scattering evaluates the beam per fragment. Single scattering still needs direct extinction.
        if (i == 0 && ls.atmosphereParent && !props.usesAtmosphericLighting())
            tint = tint.cwiseProduct(ls.parentTransmission);
        Eigen::Vector3f lightColor = tint * (light.irradiance * ls.radianceScale);
        lights.direction[i] = light.direction_obj;
        const Eigen::Vector3f diffuse = lightColor.cwiseProduct(materialDiffuse) * reflectanceScale;
        lights.diffuse[i] = diffuse;
        // Preserve relative illumination for night-texture blending.
        const float brightness = ls.calibrated
            ? (totalIrradiance > 0.0f ? tint.maxCoeff() * light.irradiance / totalIrradiance : 0.0f)
            : lightColor.maxCoeff();
        const Eigen::Vector3f specular = lightColor.cwiseProduct(materialSpecular);
        lights.brightness[i] = brightness;
        lights.specular[i] = specular;

        Eigen::Vector3f halfAngle_obj = ls.eyeDir_obj + light.direction_obj;
        if (halfAngle_obj.norm() != 0.0f)
            halfAngle_obj.normalize();
        lights.halfVector[i] = halfAngle_obj;
        if (surface)
        {
            static_assert(MaxShaderLights == std::tuple_size_v<decltype(surface->direction)>);
            surface->direction[i] << light.direction_obj, brightness;
            // Pack the source radiance in unused lanes to keep the ordinary page stride.
            surface->diffuse[i] << diffuse, source.x();
            surface->specular[i] << specular, source.y();
            surface->halfVector[i] << halfAngle_obj, source.z();
        }
    }

    eyePosition = ls.eyePos_obj;
    if (surface && props.isLitMesh())
    {
        surface->ambient << ls.ambientColor.cwiseProduct(materialDiffuse), materialOpacity;
        if (props.effects == LightingEffects::SurfaceEmission)
            surface->uv.back().head<3>() = materialEmissive;
        else
            surface->ambient.head<3>() += materialEmissive;
    }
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
                                              const Eigen::Quaternionf& orientation,
                                              celestia::engine::SurfaceParams* surface,
                                              celestia::engine::EclipseTexture* profiles)
{
    // Compute the transformation from model to world coordinates
    Eigen::Affine3f rotation(orientation.conjugate());
    Eigen::Matrix4f modelToWorld = (rotation * Eigen::Scaling(scaleFactors)).matrix();

    if (surface)
        surface->clearEclipses();
    std::array<celestia::engine::EclipseTexture::Row, MaxShaderLights * MaxShaderEclipseShadows> rows;
    const auto lightCount = std::min(ls.nLights, MaxShaderLights);
    for (unsigned int li = 0; li < lightCount; ++li)
    {
        if (!ls.shadows[li])
            continue;
        const auto& eclipses = *ls.shadows[li];
        for (unsigned int i = 0; i < MaxShaderEclipseShadows && i < eclipses.size(); ++i)
            rows[li * MaxShaderEclipseShadows + i] = eclipses[i].profile;
    }
    const bool profilesBound = (profiles ? *profiles : eclipseTexture).bind(rows);

    for (unsigned int li = 0; li < lightCount; ++li)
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
                // A negative profile radius marks the solid limb already counted in air samples.
                if (ls.atmosphereParent && shadow.caster == ls.atmosphereParent)
                    geometry.z() = -1.0f;
                if (shadow.angularVisibility)
                {
                    geometry.x() = -shadow.sunAngularRadius;
                    geometry.w() = shadow.limbOffset;
                }
                if (profilesBound && shadow.profile != nullptr)
                {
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
                if (surface)
                {
                    static_assert(std::tuple_size_v<decltype(surface->eclipses)> == MaxShaderLights * MaxShaderEclipseShadows);
                    surface->eclipses[row] = { m.row(0).transpose(), m.row(1).transpose(), geometry, source };
                }
            }
        }
    }
}

void
CelestiaGLProgram::setRingShadowParameters(const LightingState& ls,
                                           const Eigen::Vector3f& scale,
                                           celestia::engine::SurfaceParams* surface)
{
    const RingSystem& rings = *ls.shadowingRingSystem;
    ringRadius = rings.innerRadius;
    ringWidth = 1.0f / (rings.outerRadius - rings.innerRadius);
    ringPlane = Eigen::Hyperplane<float, 3>(ls.ringPlaneNormal, ls.ringCenter).coeffs();
    ringCenter = ls.ringCenter;
    ringScale = scale;
    if (surface)
    {
        surface->ringCenter << ls.ringCenter, rings.innerRadius;
        surface->ringScale << scale, 1.0f / (rings.outerRadius - rings.innerRadius);
        surface->ringPlane = Eigen::Hyperplane<float, 3>(ls.ringPlaneNormal, ls.ringCenter).coeffs();
    }

    for (unsigned int lightIndex = 0; lightIndex < props.nLights; ++lightIndex)
    {
        if (props.hasRingShadowForLight(lightIndex))
        {
            ringShadowLOD[lightIndex] = ls.ringShadows[lightIndex].texLod;
            if (surface)
                surface->ringLOD[lightIndex] = ls.ringShadows[lightIndex].texLod;
        }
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
                                           const gpu::DataTexture* scatteringTexture,
                                           float terrainInnerRadius,
                                           celestia::engine::SurfaceParams* surface)
{
    const float invMieHeight = objRadius / atmosphere.mieScaleHeight;
    const float invRayleighHeight = objRadius / atmosphere.getRayleighScaleHeight();
    Eigen::Vector3f tMieCoeff = atmosphere.mieCoeff * objRadius;
    Eigen::Vector3f tMieExtinction = tMieCoeff + atmosphere.mieAbsorption * objRadius;
    Eigen::Vector3f tRayleighCoeff   = atmosphere.rayleighCoeff * objRadius;
    Eigen::Vector3f tAbsorptionCoeff = atmosphere.absorptionCoeff * objRadius;

    float r = skySphereRadius / objRadius;
    atmosphereRadius = Eigen::Vector3f(r, r * r, atmPlanetRadius / objRadius);
    if (props.needsTransmission())
        solidRadius = terrainInnerRadius * (atmPlanetRadius / objRadius);
    atmosphereSegmentCount = static_cast<int>(segmentCount);
    atmosphereExtinctionThreshold = extinctionThreshold;

    mieCoeff = tMieCoeff;
    mieExtinction = tMieExtinction;
    if (props.multipleScattering && !surface)
    {
        scatteringTexture->bind(scatterUnit);
        gpu::TextureSlot::restoreDefault();
    }
    mieScaleHeight = invMieHeight;

    // The scattering shaders use the Schlick approximation to the
    // Henyey-Greenstein phase function because it's slightly faster
    // to compute. Convert the HG asymmetry parameter to the Schlick
    // parameter.
    float g = atmosphere.miePhaseAsymmetry;
    const float phase = atmosphere.multipleScattering ? celestia::engine::schlickParameter(g)
                                                      : 1.55f * g - 0.55f * g * g * g;
    miePhaseAsymmetry = phase;

    rayleighCoeff = tRayleighCoeff;
    if (props.dualScaleHeights)
        rayleighScaleHeight = invRayleighHeight;

    extinctionCoeff = tRayleighCoeff + tMieExtinction + tAbsorptionCoeff;
    if (surface)
    {
        const float base = atmPlanetRadius / objRadius;
        surface->radii << r, base, terrainInnerRadius * base, static_cast<float>(segmentCount);
        surface->mie << tMieCoeff, invMieHeight;
        surface->rayleigh << tRayleighCoeff, invRayleighHeight;
        surface->mieExtinction << tMieExtinction, phase;
        surface->extinction << tRayleighCoeff + tMieExtinction + tAbsorptionCoeff, extinctionThreshold;
    }
}

void
CelestiaGLProgram::setMVPMatrices(const Eigen::Matrix4f& p, const Eigen::Matrix4f& m)
{
    ProjectionMatrix = p;
    ModelViewMatrix = m;
    MVPMatrix = p * m;
}
