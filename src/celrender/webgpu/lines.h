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

struct LineSegment
{
    std::array<float, 3> start;
    std::array<float, 3> end;
    std::array<float, 4> color{ 1, 1, 1, 1 };
    std::array<float, 2> opacity{ 1, 1 };
};

class LinePipeline
{
public:
    struct Options
    {
        wgpu::TextureFormat colorFormat{ wgpu::TextureFormat::RGBA8Unorm };
        std::uint32_t samples{ 1 };
        bool depthTest{ true };
        bool depthWrite{ false };
    };

    struct Parameters
    {
        std::array<float, 16> clipFromWorld{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        std::array<float, 2> viewport{ 1, 1 };
        float width{ 1 };
    };

    explicit LinePipeline(Context& context) : m_context(context) {}
    bool initialize(const Options&, std::string& error);
    bool draw(const wgpu::RenderPassEncoder&, std::span<const LineSegment>,
              const Parameters&, std::string& error) const;

private:
    Context& m_context;
    wgpu::RenderPipeline m_pipeline;
};

} // namespace celestia::render::webgpu
