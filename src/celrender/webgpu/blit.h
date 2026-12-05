// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <string>
#include <cstdint>
#include <array>
#include <span>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

struct DisplayMapping
{
    enum class Curve { None, Exponential, ACES, Reinhard };
    Curve curve{ Curve::None };
    float exposure{ 1.0f };
    bool decodeSRGB{ false };
};

class TextureBlitter
{
public:
    struct WarpVertex
    {
        std::array<float, 2> position;
        std::array<float, 2> uv;
        float intensity;
    };
    struct Region
    {
        std::uint32_t x, y, width, height;
    };

    explicit TextureBlitter(Context& context) : m_context(context) {}
    bool initialize(wgpu::TextureFormat destinationFormat, std::string& error, std::uint32_t samples = 1);
    bool initializeWarped(wgpu::TextureFormat destinationFormat, std::span<const WarpVertex>,
                          std::span<const std::uint32_t> indices, std::string& error, std::uint32_t samples = 1);
    bool encode(const wgpu::CommandEncoder&, const wgpu::TextureView& source,
                const wgpu::TextureView& destination, std::string& error) const;
    bool encode(const wgpu::CommandEncoder&, const wgpu::TextureView& source,
                const wgpu::TextureView& destination, const DisplayMapping&, std::string& error) const;
    bool encode(const wgpu::CommandEncoder&, const wgpu::TextureView& source,
                const RenderTarget& destination, const DisplayMapping&, std::string& error) const;
    bool encodeRegion(const wgpu::CommandEncoder&, const wgpu::TextureView& source,
                      const RenderTarget& destination, const Region&, std::string& error) const;

private:
    struct Uniforms
    {
        std::uint32_t curve;
        float exposure;
        float screenRatio;
        std::uint32_t flags;
        bool operator==(const Uniforms&) const = default;
    };

    bool initializePipeline(wgpu::TextureFormat, std::string& error, std::uint32_t samples, bool warped);
    bool encodeAttachments(const wgpu::CommandEncoder&, const wgpu::TextureView& source,
                           const wgpu::TextureView& destination, const wgpu::TextureView& resolve,
                           const DisplayMapping&, float screenRatio, std::string& error,
                           const Region* = nullptr) const;
    Context& m_context;
    wgpu::Sampler m_sampler;
    wgpu::RenderPipeline m_pipeline;
    mutable wgpu::BindGroup m_bindGroup;
    mutable wgpu::TextureView m_source;
    mutable Uniforms m_uniforms{};
    wgpu::Buffer m_vertices;
    wgpu::Buffer m_indices;
    std::uint32_t m_indexCount{ 0 };
    std::uint32_t m_samples{ 1 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
};

} // namespace celestia::render::webgpu
