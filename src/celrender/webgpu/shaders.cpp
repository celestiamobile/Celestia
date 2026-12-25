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
    Sources load(StaticShaderProperties props, std::string_view, bool) override
    {
        using Options = StaticShaderOptions;
        if (props.shader == StaticShader::PsfStarPoint && props.options == Options::Billboard)
            return { readShader("shaders/psfstar_vert.wgsl"), readShader("shaders/psfstar_frag.wgsl") };

        auto vertex = readShader("shaders/quad_vert.wgsl");
        if (props.shader == StaticShader::sRGB && props.options == (Options::Bloom | Options::ConvertToSRGB))
            return { std::move(vertex), readShader("shaders/srgb_frag.wgsl") };
        if (props.shader == StaticShader::BloomDownsample && props.options == Options::BloomPrefilter)
            return { std::move(vertex), readShader("shaders/bloomprefilter_frag.wgsl") };
        if ((props.shader != StaticShader::BloomDownsample && props.shader != StaticShader::BloomUpsample) ||
            (props.options != Options::None && props.options != Options::BloomCoarse))
            return {};
        auto fragment = readShader(props.shader == StaticShader::BloomDownsample
                                  ? "shaders/bloomdownsample_frag.wgsl" : "shaders/bloomupsample_frag.wgsl");
        if (fragment.empty())
            return {};
        fragment.insert(0, props.options == Options::BloomCoarse ? "const coarse = true;\n" : "const coarse = false;\n");
        return { std::move(vertex), std::move(fragment) };
    }
};
} // namespace

std::unique_ptr<ShaderSourceProvider> createShaderSources()
{
    return std::make_unique<ShaderSources>();
}

} // namespace celestia::webgpu
