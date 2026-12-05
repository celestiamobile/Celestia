// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;
class Texture2D;

struct SpriteInstance
{
    std::array<float, 3> position;
    float radius;
    std::array<float, 4> color;
    float density{ 0 };
};

class SpriteBatch
{
public:
    static std::unique_ptr<SpriteBatch> create(Context&, std::span<const SpriteInstance>, std::string& error);
    std::uint32_t size() const { return m_size; }

private:
    friend class SpritePipeline;
    SpriteBatch() = default;
    wgpu::Buffer m_buffer;
    std::uint32_t m_size{ 0 };
};

class SpritePipeline
{
public:
    struct Options
    {
        wgpu::TextureFormat colorFormat{ wgpu::TextureFormat::RGBA8Unorm };
        std::uint32_t samples{ 1 };
        bool depthTest{ false };
        bool additive{ false };
    };

    struct Parameters
    {
        std::array<float, 16> clipFromView{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        std::array<float, 16> viewFromModel{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        // Radius scale, brightness, angular fade limit (pixel angle for globular stars), reference W.
        std::array<float, 4> sprite{ 1, 1, 0, 0 };
        // Globular pixel weight, morph distance, center depth, and DPI scale; zero morph disables it.
        std::array<float, 4> cluster{ 0, 0, 0, 1 };
        // A nonzero viewport selects pixel-sized billboards; z snaps basic points to pixel centers.
        std::array<float, 4> raster{};
    };

    explicit SpritePipeline(Context& context) : m_context(context) {}
    bool initialize(const Options&, std::string& error);
    bool draw(const wgpu::RenderPassEncoder&, const SpriteBatch&, std::uint32_t count,
              const Texture2D&, const Parameters&, std::string& error) const;

private:
    Context& m_context;
    wgpu::RenderPipeline m_pipeline;
};

} // namespace celestia::render::webgpu
