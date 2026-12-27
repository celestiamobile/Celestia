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
    Sources load(const ShaderProperties&, bool) override { return {}; }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view, bool) override
    {
        using S = StaticShader;
        using O = StaticShaderOptions;
        auto has = [&](O option) { return util::is_set(props.options, option); };
        std::string name;
        switch (props.shader)
        {
        case S::Galaxy: name = "galaxy"; break;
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
