// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;
class VirtualTexture;
class TextureCache;

class Texture2D
{
public:
    struct Options
    {
        bool sRGB{ true };
        bool mipmaps{ true };
        std::uint16_t anisotropy{ 1 };
        wgpu::AddressMode addressU{ wgpu::AddressMode::Repeat };
        wgpu::AddressMode addressV{ wgpu::AddressMode::Repeat };
    };

    static std::unique_ptr<Texture2D> create(Context&, std::uint32_t width, std::uint32_t height,
                                            std::span<const std::byte> rgba,
                                            const Options&, std::string& error);
    static std::unique_ptr<Texture2D> createMipmapped(
        Context&, std::uint32_t width, std::uint32_t height,
        std::span<const std::span<const std::byte>> mipLevels, const Options&, std::string& error);
    static std::unique_ptr<Texture2D> createCompressed(
        Context&, std::uint32_t width, std::uint32_t height, wgpu::TextureFormat,
        std::span<const std::span<const std::byte>> mipLevels, const Options&, std::string& error);
    static std::unique_ptr<Texture2D> createTileAtlas(
        Context&, std::uint32_t tileSize, std::uint32_t gridSize, std::uint32_t layers,
        const Options&, std::string& error);

    const wgpu::Texture& texture() const { return m_texture; }
    const wgpu::TextureView& view() const { return m_view; }
    const wgpu::TextureView& arrayView() const { return m_arrayView; }
    const wgpu::Sampler& sampler() const { return m_sampler; }
    bool hasAlpha() const { return m_hasAlpha; }
    bool normalInAlphaGreen() const { return m_normalInAlphaGreen; }
    bool pending() const { return m_pending; }
    const wgpu::Buffer& virtualMapping() const { return m_virtualMapping; }

private:
    friend class VirtualTexture;
    friend class TextureCache;
    Texture2D() = default;
    wgpu::Texture m_texture;
    wgpu::TextureView m_view;
    wgpu::TextureView m_arrayView;
    wgpu::Sampler m_sampler;
    wgpu::Buffer m_virtualMapping;
    bool m_hasAlpha{ false };
    bool m_normalInAlphaGreen{ false };
    bool m_pending{ false };
};

} // namespace celestia::render::webgpu
