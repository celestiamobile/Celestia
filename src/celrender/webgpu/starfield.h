// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;

struct StarInstance
{
    std::array<float, 3> position;
    float peakRadiance;
    std::array<float, 3> color;
    float alpha{ 1.0f };
    float limbRadius{ 0.0f };
};

class StarField
{
public:
    enum class Mode { Point, Glow };

    struct Parameters
    {
        // Column-major matrix using the engine's OpenGL clip-depth convention.
        std::array<float, 16> clipFromWorld;
        std::array<float, 2> viewport;
        float pointRadius{ 1.5f };
        float pointScale{ 1.0f };
        float optimization{ 0.1f };
        float minimumRadiance{ 1.0f / 255.0f };
        float shellRadius{ 0.0f };
    };

    explicit StarField(Context& context) : m_context(context) {}
    bool initialize(wgpu::TextureFormat colorFormat, std::uint32_t samples, std::string& error);
    bool draw(const wgpu::RenderPassEncoder&, std::span<const StarInstance>,
              const Parameters&, Mode, std::string& error) const;

private:
    Context& m_context;
    wgpu::BindGroupLayout m_bindGroupLayout;
    wgpu::RenderPipeline m_pointPipeline;
    wgpu::RenderPipeline m_glowPipeline;
};

} // namespace celestia::render::webgpu
