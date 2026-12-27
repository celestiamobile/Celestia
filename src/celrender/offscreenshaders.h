// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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
        constexpr auto supported = TexUsage::TextureCoordTransform | TexUsage::DiffuseTexture |
                                   TexUsage::NormalTexture | TexUsage::CompressedNormalTexture;
        auto uses = [&](TexUsage usage) { return util::is_set(props.texUsage, usage); };
        if (!uses(TexUsage::TextureCoordTransform) || (props.texUsage & ~supported) != TexUsage::None ||
            (props.lightModel != LightingModel::DiffuseModel &&
             props.lightModel != (LightingModel::DiffuseModel | LightingModel::LunarLambertModel)) ||
            props.shadowCounts != ShadowMask::None || props.nLights > MaxShaderLights ||
            (props.effects != LightingEffects::None && props.effects != LightingEffects::SurfacePsf))
            return {};
        std::string name = "surface_";
        if (uses(TexUsage::DiffuseTexture))
            name += uses(TexUsage::NormalTexture) ? "diffuse_" : "diffuse";
        else if (!uses(TexUsage::NormalTexture))
            name += "plain";
        if (uses(TexUsage::NormalTexture))
            name += uses(TexUsage::CompressedNormalTexture) ? "compressed" : "normal";
        auto code = readModule(name + "_" + std::to_string(props.nLights) + (fisheye ? "_true" : "_false"));
        return { code, std::move(code) };
    }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view, bool fisheye) override
    {
        using S = StaticShader;
        using O = StaticShaderOptions;
        auto has = [&](O option) { return util::is_set(props.options, option); };
        std::string name;
        switch (props.shader)
        {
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
            if (props.options != O::PreserveDepth)
                return {};
            name = props.shader == S::Text ? "text" : "crosshair";
            break;
        case S::SelPointer: name = "selpointer"; break;
        case S::SkyLine:
            name = has(O::Orbit) ? "orbit" : "skyline";
            name += has(O::LineAsTriangles) ? "_wide" : "_native";
            if (has(O::PreserveDepth))
                name += "_depth";
            break;
        case S::Star:
        case S::PsfStarPoint:
        case S::PsfStarGlow:
            if (props.options != O::Billboard)
                return {};
            if (props.shader != S::Star)
                return { readModule("psfstar_vert"), readModule("psfstar_frag") };
            name = "star";
            break;
        case S::sRGB:
            if (props.options != O::Bloom)
                return {};
            return { readModule("quad_vert"), readModule("srgb_frag") };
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
        return { code, std::move(code) };
    }
};
} // namespace celestia::gpu
