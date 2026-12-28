// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <celengine/shadermanager.h>

namespace celestia::gpu
{
class OffscreenShaderSources final : public ShaderSourceProvider
{
public:
    explicit OffscreenShaderSources(std::string (*read)(const std::string&)) : readModule(read) {}

private:
    std::string (*readModule)(const std::string&);
    Sources load(const ShaderProperties& props, bool fisheye) override
    {
        auto uses = [&](TexUsage usage) { return util::is_set(props.texUsage, usage); };
        const auto model = props.lightModel & ~LightingModel::LunarLambertModel;
        if (props.nLights > MaxShaderLights)
            return {};
        Sources result;
        result.sceneLight = true;
        auto& data = result.specialization;
        data.resize(16);
        unsigned int bit = 0;
#define FLAG(name, value) data[bit / 32] |= static_cast<std::uint32_t>(value) << (bit % 32); ++bit;
#include "offscreenflags.inc"
#undef FLAG
        data[2] = static_cast<std::uint32_t>(props.shadowCounts);
        data[3] = props.nLights;
        data[4] = props.gltfMaps;
        if (model != LightingModel::GltfModel)
        {
            for (unsigned int i = 0; i < SurfaceMaps.size(); ++i)
                if (uses(SurfaceMaps[i]))
                    data[4] |= 1u << i;
            if (uses(TexUsage::GroundAlbedoTexture))
                data[4] |= 1u << 6;
            if (uses(TexUsage::CloudShadowTexture))
                data[4] |= 1u << 7;
        }
        for (unsigned int i = 0; i < props.nLights; ++i)
            if (props.hasCloudShadowForLight(i))
                data[5] |= 1u << i;

        auto fallback = [&](unsigned int slot, unsigned int sampler)
        {
            result.fallbackSamplers.push_back({ nullptr, slot, sampler });
        };
        const bool size = uses(TexUsage::PointSprite | TexUsage::StaticSizeAttribute);
        std::string name;
        if (model == LightingModel::RingIllumModel)
        {
            name = uses(TexUsage::ScreenRing) ? "ring_screen" : "ring";
            if (!uses(TexUsage::DiffuseTexture))
                fallback(0, 1);
        }
        else if (model == LightingModel::EmissiveModel ||
                 (model == LightingModel::UnlitModel && props.texUsage == TexUsage::VertexColors))
        {
            name = "emissive";
            if (props.animatedMesh)
                name += "_node";
            if (uses(TexUsage::VertexColors))
                name += "_color";
            if (size)
                name += "_size";
            if (!props.usePointSize() && uses(TexUsage::DiffuseTexture | TexUsage::EmissiveTexture))
                name += "_uv";
            for (unsigned int i = std::popcount(data[4]); i < 2; ++i)
                fallback(i, 3 + i);
        }
        else
        {
            const auto layout = props.surfaceLayout();
            if (!props.isLitMesh() && !props.hasTextureCoordTransform() && model != LightingModel::AtmosphereModel)
                return {};
            name = "surface_" + std::to_string(layout);
            result.fragment = readModule(name + (props.hasShadowMap() ? "_shadow_frag" : "_frag"));
            if (props.animatedMesh)
                name += "_node";
            if (props.hasShadowMap())
                name += "_shadow";
            if (model == LightingModel::GltfModel)
            {
                name += props.gltfSecondaryUV ? "_gltf2" : "_gltf";
            }
            else if (layout < 3)
            {
                const bool particle = model == LightingModel::ParticleModel;
                if (particle)
                    name += "_particle";
                else if (props.isLitMesh() && model != LightingModel::ParticleDiffuseModel)
                    name += "_normal";
                if ((data[4] & ~(1u << 6)) && !props.defaultMeshUV && !particle &&
                    (!props.usePointSize() || uses(TexUsage::NormalTexture | TexUsage::EmissiveTexture | TexUsage::SpecularTexture)))
                    name += "_uv";
                if (uses(TexUsage::NormalTexture))
                    name += "_tangent";
                if (size)
                    name += "_size";
            }
            name += "_vert";
            for (unsigned int i = std::popcount(data[4]); i < 7; ++i)
                fallback(i, 7 + i);
            if (layout != 0 && !props.multipleScattering)
                fallback(17, 18);
            if (layout != 0 && !uses(TexUsage::RingShadowTexture))
                fallback(19, 20);
            result.fallbackData = layout >= 2 && !props.hasEclipseShadows();
            if (layout == 4)
                for (unsigned int i = 0; i < RegionMaps.size(); ++i)
                    if (!uses(RegionMaps[i]))
                        fallback(27 + 2 * i, 28 + 2 * i);
        }
        result.vertex = readModule(name);
        if (!name.ends_with("_vert"))
            result.fragment = result.vertex;
        return result;
    }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view shaderName, bool fisheye) override
    {
        using S = StaticShader;
        using O = StaticShaderOptions;
        auto has = [&](O option) { return util::is_set(props.options, option); };
        std::string name;
        const std::string depth = !has(O::PreserveDepth) ? "" : has(O::MultisampleDepth) ? "_ms" : "_depth";
        const char* projection = fisheye ? "_true" : "_false";
        if (props.isExposure())
            return { readModule("quad_vert"), readModule(std::string(shaderName) + "_frag") };
        switch (props.shader)
        {
        case S::Comet: name = std::string("comet") + projection; break;
        case S::SurfacePsf: name = "surfacepsf"; break;
        case S::Globular:
        case S::Tidal:
            name = props.shader == S::Globular ? "globular" : "tidal";
            if (has(O::CalibratedLighting))
                name += "_calibrated";
            name += projection;
            break;
        case S::Depth:
            name = "depth";
            if (has(O::AlphaMask))
                name += "_mask";
            if (has(O::BaseMap))
                name += has(O::SecondaryUV) ? "_uv2" : "_uv";
            if (has(O::Billboard))
                name += "_point";
            break;
        case S::Overlay:
        case S::ScriptOverlay:
            name = props.shader == S::Overlay ? "overlay" : "scriptoverlay";
            if (has(O::BaseMap))
                name += has(O::BorderClamp) ? "_border" : "_texture";
            break;
        case S::WarpMesh:
            if (props.options != O::None)
                return { readModule("quad_vert"), readModule(has(O::ClearTransparent) ? "transparent_frag" : "opaque_frag") };
            name = "warpmesh";
            break;
        case S::Galaxy: name = "galaxy"; break;
        case S::GalaxyVolume:
            name = "volume_";
            if (has(O::GalaxyComposite))
                name += "composite";
            else if (has(O::GalaxyPoints))
                name += "points";
            else if (has(O::GalaxyClusters))
                name += has(O::SingleSampleDisk) ? "disk_cluster" : "cluster";
            else
                name += has(O::SingleSampleDisk) ? "disk" : "general";
            name += !has(O::SurfaceBrightness) ? "_calibrated" : has(O::ConvertToSRGB) ? "_srgb" : "_linear";
            name += fisheye ? "_true" : "_false";
            break;
        case S::Text:
        case S::Crosshair:
            name = (props.shader == S::Text ? "text" : "crosshair") + depth;
            break;
        case S::SelPointer: name = "selpointer"; break;
        case S::SkyLine:
            name = has(O::Orbit) ? "orbit" : "skyline";
            name += has(O::LineAsTriangles) ? "_wide" : "_native";
            name += depth;
            break;
        case S::Star:
        case S::PsfStarPoint:
        case S::PsfStarGlow:
            if (props.options != O::Billboard)
                return {};
            if (props.shader != S::Star)
                return { readModule("psfstar_vert"), readModule("psfstar_frag"), true };
            name = "star";
            break;
        case S::sRGB:
            return { readModule("quad_vert"), readModule("srgb" + depth + "_frag") };
        case S::BloomDownsample:
        case S::BloomUpsample:
            if (props.options == O::BloomPrefilter && props.shader == S::BloomDownsample)
                return { readModule("quad_vert"), readModule("bloomprefilter_frag") };
            if (props.options != O::None && props.options != O::BloomCoarse)
                return {};
            name = props.shader == S::BloomDownsample ? "bloomdownsample" : "bloomupsample";
            return { readModule("quad_vert"), readModule(name + (has(O::BloomCoarse) ? "_coarse_frag" : "_frag")) };
        default: return {};
        }
        auto code = readModule(name);
        const bool scene = props.shader == S::Galaxy || props.shader == S::GalaxyVolume ||
                           props.shader == S::Comet || props.shader == S::SurfacePsf ||
                           props.shader == S::Globular || props.shader == S::Tidal ||
                           props.shader == S::SkyLine || props.shader == S::Star;
        return { code, std::move(code), scene };
    }
};
} // namespace celestia::gpu
