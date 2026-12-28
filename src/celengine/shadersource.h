// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <celrender/shaderprogram.h>

struct ShaderProperties;
struct StaticShaderProperties;

class ShaderSourceProvider
{
public:
    struct Sources
    {
        std::string vertex;
        std::string fragment;
        bool sceneLight{};
        // Offline variants share a fixed resource layout across materials.
        std::vector<std::uint32_t> specialization{};
        std::vector<celestia::gpu::ShaderProgram::TextureSampler> fallbackSamplers{};
        bool fallbackData{};
    };

    virtual ~ShaderSourceProvider() = default;
    virtual Sources load(const ShaderProperties&, bool fisheye) = 0;
    virtual Sources load(StaticShaderProperties, std::string_view name, bool fisheye) = 0;
    virtual Sources error() const = 0;
};
