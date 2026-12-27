// SPDX-License-Identifier: GPL-2.0-or-later

#include <celengine/shadermanager.h>
#include <fstream>
#include <iostream>
#include <iterator>

namespace celestia::webgpu
{
std::string readShader(const char* path)
{
    std::ifstream input(path);
    if (!input)
    {
        std::cerr << "Cannot open " << path << '\n';
        return {};
    }
    return { std::istreambuf_iterator<char>(input), {} };
}

namespace
{
class ShaderSources final : public ShaderSourceProvider
{
    Sources load(const ShaderProperties&, bool) override { return {}; }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view, bool fisheye) override
    {
        using Options = StaticShaderOptions;
        if (props.shader == StaticShader::Globular || props.shader == StaticShader::Tidal)
        {
            const bool calibrated = util::is_set(props.options, Options::CalibratedLighting);
            auto common = readShader("shaders/cluster.wgsl");
            auto variant = props.shader == StaticShader::Globular
                ? readShader(calibrated ? "shaders/globular_calibrated.wgsl" : "shaders/globular.wgsl")
                : readShader(calibrated ? "shaders/tidal_calibrated.wgsl" : "shaders/tidal.wgsl");
            if (common.empty() || variant.empty())
                return {};
            common += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            common += variant;
            return { common, std::move(common) };
        }
        if (props.shader == StaticShader::Galaxy)
        {
            auto galaxy = readShader("shaders/galaxy.wgsl");
            return { galaxy, std::move(galaxy) };
        }
        if (props.shader == StaticShader::Text && props.options == Options::PreserveDepth)
        {
            auto text = readShader("shaders/text.wgsl");
            return { text, std::move(text) };
        }
        if (props.shader == StaticShader::Crosshair && props.options == Options::PreserveDepth)
        {
            auto cursor = readShader("shaders/crosshair.wgsl");
            return { cursor, std::move(cursor) };
        }
        if (props.shader == StaticShader::SelPointer)
        {
            auto pointer = readShader("shaders/selpointer.wgsl");
            return { pointer, std::move(pointer) };
        }
        if (props.shader == StaticShader::SkyLine)
        {
            auto line = readShader("shaders/skyline.wgsl");
            const bool wide = util::is_set(props.options, Options::LineAsTriangles);
            const bool orbit = util::is_set(props.options, Options::Orbit);
            auto variant = orbit ? readShader(wide ? "shaders/orbit_wide.wgsl" : "shaders/orbit_native.wgsl")
                                 : readShader(wide ? "shaders/skyline_wide.wgsl" : "shaders/skyline_native.wgsl");
            if (line.empty() || variant.empty())
                return {};
            if (util::is_set(props.options, Options::PreserveDepth))
            {
                line += readShader("shaders/marker_depth.wgsl");
            }
            else
            {
                line += "fn checkDepth(position: vec4f) {}\n";
            }
            line += variant;
            return { line, std::move(line) };
        }
        if (props.shader == StaticShader::Star && props.options == Options::Billboard)
        {
            auto star = readShader("shaders/star.wgsl");
            return { star, std::move(star) };
        }
        if ((props.shader == StaticShader::PsfStarPoint || props.shader == StaticShader::PsfStarGlow) &&
            props.options == Options::Billboard)
            return { readShader("shaders/psfstar_vert.wgsl"), readShader("shaders/psfstar_frag.wgsl") };

        auto vertex = readShader("shaders/quad_vert.wgsl");
        if (props.shader == StaticShader::sRGB && props.options == Options::Bloom)
            return { std::move(vertex), readShader("shaders/srgb_frag.wgsl") };
        if (props.shader == StaticShader::BloomDownsample && props.options == Options::BloomPrefilter)
            return { std::move(vertex), readShader("shaders/bloomprefilter_frag.wgsl") };
        if (props.options != Options::None && props.options != Options::BloomCoarse)
            return {};
        const bool coarse = props.options == Options::BloomCoarse;
        if (props.shader == StaticShader::BloomDownsample)
            return { std::move(vertex), readShader(coarse ? "shaders/bloomdownsample_coarse_frag.wgsl"
                                                          : "shaders/bloomdownsample_frag.wgsl") };
        if (props.shader == StaticShader::BloomUpsample)
            return { std::move(vertex), readShader(coarse ? "shaders/bloomupsample_coarse_frag.wgsl"
                                                          : "shaders/bloomupsample_frag.wgsl") };
        return {};
    }
};
} // namespace

std::unique_ptr<ShaderSourceProvider> createShaderSources()
{
    return std::make_unique<ShaderSources>();
}

} // namespace celestia::webgpu
