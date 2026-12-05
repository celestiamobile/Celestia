// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;

class RenderTarget
{
public:
    explicit RenderTarget(Context& context) : m_context(context) {}
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;

    bool resize(std::uint32_t width, std::uint32_t height, std::uint32_t samples,
                std::string& error, wgpu::TextureFormat format = ColorFormat);
    wgpu::RenderPassEncoder beginPass(const wgpu::CommandEncoder&, const wgpu::Color& clear,
                                      bool clearAttachments = true, bool clearDepth = false,
                                      bool attachDepth = true,
                                      const wgpu::TextureView& depthOverride = nullptr,
                                      bool readOnlyDepth = false) const;
    // Tightly packed native-format pixels: RGBA8 bytes or RGBA16 binary16 values.
    bool readPixels(std::vector<std::byte>& pixels, std::string& error) const;

    std::uint32_t width() const { return m_width; }
    std::uint32_t height() const { return m_height; }
    std::uint32_t samples() const { return m_samples; }
    wgpu::TextureFormat format() const { return m_format; }
    const wgpu::TextureView& colorView() const { return m_colorView; }
    const wgpu::TextureView& renderColorView() const { return m_samples > 1 ? m_multisampleView : m_colorView; }
    const wgpu::TextureView& depthView() const { return m_depthView; }
    static constexpr wgpu::TextureFormat ColorFormat = wgpu::TextureFormat::RGBA8Unorm;
    static constexpr wgpu::TextureFormat DepthFormat = wgpu::TextureFormat::Depth32Float;

private:
    Context& m_context;
    wgpu::Texture m_color;
    wgpu::TextureView m_colorView;
    wgpu::Texture m_multisampleColor;
    wgpu::TextureView m_multisampleView;
    wgpu::Texture m_depth;
    wgpu::TextureView m_depthView;
    std::uint32_t m_width{ 0 };
    std::uint32_t m_height{ 0 };
    std::uint32_t m_samples{ 1 };
    wgpu::TextureFormat m_format{ ColorFormat };
};

} // namespace celestia::render::webgpu
