// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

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
    };

    virtual ~ShaderSourceProvider() = default;
    virtual Sources load(const ShaderProperties&) = 0;
    virtual Sources load(StaticShaderProperties, std::string_view name) = 0;
    virtual Sources error() const = 0;
    virtual std::string terrainCompute(bool /*streamed*/) { return {}; }
    virtual std::string exposureCompute() { return {}; }
};
