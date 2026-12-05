// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "texture.h"

#include <algorithm>
#include <bit>

#include "blit.h"
#include "context.h"

namespace celestia::render::webgpu
{

std::unique_ptr<Texture2D>
Texture2D::createTileAtlas(Context& context, std::uint32_t tileSize, std::uint32_t gridSize,
                            std::uint32_t layers, const Options& options, std::string& error)
{
    error.clear();
    if (!std::has_single_bit(tileSize) || !std::has_single_bit(gridSize) ||
        layers == 0 || layers > context.limits().maxTextureArrayLayers ||
        tileSize > context.limits().maxTextureDimension2D / gridSize ||
        options.anisotropy < 1 || options.anisotropy > 16 || !context.healthy())
    {
        error = "Invalid WebGPU virtual texture atlas dimensions.";
        return nullptr;
    }
    auto texture = std::unique_ptr<Texture2D>(new Texture2D());
    wgpu::TextureDescriptor descriptor;
    descriptor.label = "Celestia streamed virtual texture atlas";
    descriptor.size = { tileSize * gridSize, tileSize * gridSize, layers };
    descriptor.mipLevelCount = std::bit_width(tileSize);
    descriptor.format = options.sRGB ? wgpu::TextureFormat::RGBA8UnormSrgb : wgpu::TextureFormat::RGBA8Unorm;
    descriptor.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::CopySrc;
    texture->m_texture = context.device().CreateTexture(&descriptor);
    wgpu::TextureViewDescriptor view;
    view.dimension = wgpu::TextureViewDimension::e2D;
    view.arrayLayerCount = 1;
    texture->m_view = texture->m_texture.CreateView(&view);
    view.dimension = wgpu::TextureViewDimension::e2DArray;
    view.arrayLayerCount = layers;
    texture->m_arrayView = texture->m_texture.CreateView(&view);
    wgpu::SamplerDescriptor sampler;
    sampler.addressModeU = sampler.addressModeV = wgpu::AddressMode::ClampToEdge;
    sampler.magFilter = sampler.minFilter = wgpu::FilterMode::Linear;
    sampler.mipmapFilter = wgpu::MipmapFilterMode::Linear;
    sampler.maxAnisotropy = options.anisotropy;
    sampler.lodMaxClamp = static_cast<float>(descriptor.mipLevelCount - 1);
    texture->m_sampler = context.device().CreateSampler(&sampler);
    if (!context.healthy())
    {
        error = "Could not allocate WebGPU virtual texture atlas.";
        return nullptr;
    }
    return texture;
}

std::unique_ptr<Texture2D>
Texture2D::create(Context& context, std::uint32_t width, std::uint32_t height,
                  std::span<const std::byte> rgba, const Options& options, std::string& error)
{
    return createMipmapped(context, width, height, std::span(&rgba, 1), options, error);
}

std::unique_ptr<Texture2D>
Texture2D::createMipmapped(Context& context, std::uint32_t width, std::uint32_t height,
                           std::span<const std::span<const std::byte>> mipLevels,
                           const Options& options, std::string& error)
{
    error.clear();
    if (width == 0 || height == 0 ||
        width > context.limits().maxTextureDimension2D ||
        height > context.limits().maxTextureDimension2D ||
        mipLevels.empty() || mipLevels.size() > std::bit_width(std::max(width, height)) ||
        options.anisotropy < 1 || options.anisotropy > 16 || !context.healthy())
    {
        error = "Invalid WebGPU RGBA texture dimensions, data size, or unhealthy device.";
        return nullptr;
    }
    for (std::size_t level = 0; level < mipLevels.size(); ++level)
    {
        auto expected = static_cast<std::uint64_t>(std::max(1u, width >> level)) *
                        std::max(1u, height >> level) * 4;
        if (mipLevels[level].size() != expected)
        {
            error = "Invalid WebGPU RGBA texture mip data size.";
            return nullptr;
        }
    }
    auto texture = std::unique_ptr<Texture2D>(new Texture2D());
    for (const auto& rgba : mipLevels)
        for (std::size_t offset = 3; offset < rgba.size(); offset += 4)
            texture->m_hasAlpha |= rgba[offset] != std::byte{ 255 };
    wgpu::TextureDescriptor descriptor;
    descriptor.label = "Celestia image texture";
    descriptor.size = { width, height, 1 };
    bool generateMipmaps = options.mipmaps && mipLevels.size() == 1;
    descriptor.mipLevelCount = !options.mipmaps ? 1 : generateMipmaps
        ? std::bit_width(std::max(width, height)) : static_cast<std::uint32_t>(mipLevels.size());
    descriptor.format = options.sRGB ? wgpu::TextureFormat::RGBA8UnormSrgb : wgpu::TextureFormat::RGBA8Unorm;
    descriptor.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst |
                       wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc;
    texture->m_texture = context.device().CreateTexture(&descriptor);
    texture->m_view = texture->m_texture.CreateView();
    wgpu::TextureViewDescriptor arrayView;
    arrayView.dimension = wgpu::TextureViewDimension::e2DArray;
    texture->m_arrayView = texture->m_texture.CreateView(&arrayView);
    auto uploadCount = options.mipmaps ? mipLevels.size() : 1;
    for (std::uint32_t level = 0; level < uploadCount; ++level)
    {
        wgpu::TexelCopyTextureInfo destination;
        destination.texture = texture->m_texture;
        destination.mipLevel = level;
        wgpu::Extent3D extent{ std::max(1u, width >> level), std::max(1u, height >> level), 1 };
        wgpu::TexelCopyBufferLayout layout;
        layout.bytesPerRow = extent.width * 4;
        layout.rowsPerImage = extent.height;
        context.queue().WriteTexture(&destination, mipLevels[level].data(), mipLevels[level].size(),
                                     &layout, &extent);
    }

    if (generateMipmaps && descriptor.mipLevelCount > 1)
    {
        TextureBlitter blitter(context);
        if (!blitter.initialize(descriptor.format, error))
            return nullptr;
        auto encoder = context.device().CreateCommandEncoder();
        for (std::uint32_t level = 1; level < descriptor.mipLevelCount; ++level)
        {
            wgpu::TextureViewDescriptor view;
            view.baseMipLevel = level - 1;
            view.mipLevelCount = 1;
            auto source = texture->m_texture.CreateView(&view);
            view.baseMipLevel = level;
            auto output = texture->m_texture.CreateView(&view);
            if (!blitter.encode(encoder, source, output, error))
                return nullptr;
        }
        auto commands = encoder.Finish();
        context.queue().Submit(1, &commands);
    }
    wgpu::SamplerDescriptor sampler;
    sampler.addressModeU = options.addressU;
    sampler.addressModeV = options.addressV;
    sampler.magFilter = wgpu::FilterMode::Linear;
    sampler.minFilter = wgpu::FilterMode::Linear;
    sampler.mipmapFilter = wgpu::MipmapFilterMode::Linear;
    sampler.maxAnisotropy = options.anisotropy;
    sampler.lodMaxClamp = static_cast<float>(descriptor.mipLevelCount - 1);
    texture->m_sampler = context.device().CreateSampler(&sampler);
    if (!context.healthy())
    {
        error = "WebGPU image texture upload failed.";
        return nullptr;
    }
    return texture;
}

std::unique_ptr<Texture2D>
Texture2D::createCompressed(Context& context, std::uint32_t width, std::uint32_t height,
                            wgpu::TextureFormat format,
                            std::span<const std::span<const std::byte>> mipLevels,
                            const Options& options, std::string& error)
{
    error.clear();
    std::uint32_t blockBytes;
    switch (format)
    {
    case wgpu::TextureFormat::BC1RGBAUnorm:
    case wgpu::TextureFormat::BC1RGBAUnormSrgb: blockBytes = 8; break;
    case wgpu::TextureFormat::BC2RGBAUnorm:
    case wgpu::TextureFormat::BC2RGBAUnormSrgb:
    case wgpu::TextureFormat::BC3RGBAUnorm:
    case wgpu::TextureFormat::BC3RGBAUnormSrgb:
    case wgpu::TextureFormat::BC7RGBAUnorm:
    case wgpu::TextureFormat::BC7RGBAUnormSrgb: blockBytes = 16; break;
    default:
        error = "Unsupported WebGPU block-compressed texture format.";
        return nullptr;
    }
    if (width == 0 || height == 0 || width % 4 != 0 || height % 4 != 0 ||
        width > context.limits().maxTextureDimension2D ||
        height > context.limits().maxTextureDimension2D ||
        mipLevels.empty() || mipLevels.size() > std::bit_width(std::max(width, height)) ||
        options.anisotropy < 1 || options.anisotropy > 16 ||
        !context.device().HasFeature(wgpu::FeatureName::TextureCompressionBC) || !context.healthy())
    {
        error = "Invalid WebGPU compressed texture dimensions, mip count, or unsupported BC compression.";
        return nullptr;
    }
    for (std::size_t level = 0; level < mipLevels.size(); ++level)
    {
        std::size_t blocksX = (std::max(1u, width >> level) + 3) / 4;
        std::size_t blocksY = (std::max(1u, height >> level) + 3) / 4;
        if (mipLevels[level].size() != blocksX * blocksY * blockBytes)
        {
            error = "Invalid WebGPU compressed texture mip data size.";
            return nullptr;
        }
    }
    auto texture = std::unique_ptr<Texture2D>(new Texture2D());
    texture->m_hasAlpha = blockBytes == 16;
    wgpu::TextureDescriptor descriptor;
    descriptor.label = "Celestia compressed image texture";
    descriptor.size = { width, height, 1 };
    descriptor.format = format;
    descriptor.mipLevelCount = options.mipmaps ? static_cast<std::uint32_t>(mipLevels.size()) : 1;
    descriptor.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    texture->m_texture = context.device().CreateTexture(&descriptor);
    texture->m_view = texture->m_texture.CreateView();
    wgpu::TextureViewDescriptor arrayView;
    arrayView.dimension = wgpu::TextureViewDimension::e2DArray;
    texture->m_arrayView = texture->m_texture.CreateView(&arrayView);
    for (std::uint32_t level = 0; level < descriptor.mipLevelCount; ++level)
    {
        wgpu::Extent3D extent{ (std::max(1u, width >> level) + 3) / 4 * 4,
                               (std::max(1u, height >> level) + 3) / 4 * 4, 1 };
        wgpu::TexelCopyTextureInfo destination;
        destination.texture = texture->m_texture;
        destination.mipLevel = level;
        wgpu::TexelCopyBufferLayout layout;
        layout.bytesPerRow = extent.width / 4 * blockBytes;
        layout.rowsPerImage = extent.height / 4;
        context.queue().WriteTexture(&destination, mipLevels[level].data(), mipLevels[level].size(),
                                     &layout, &extent);
    }
    wgpu::SamplerDescriptor sampler;
    sampler.addressModeU = options.addressU;
    sampler.addressModeV = options.addressV;
    sampler.magFilter = wgpu::FilterMode::Linear;
    sampler.minFilter = wgpu::FilterMode::Linear;
    sampler.mipmapFilter = wgpu::MipmapFilterMode::Linear;
    sampler.maxAnisotropy = options.anisotropy;
    sampler.lodMaxClamp = static_cast<float>(descriptor.mipLevelCount - 1);
    texture->m_sampler = context.device().CreateSampler(&sampler);
    if (!context.healthy())
    {
        error = "WebGPU compressed texture upload failed.";
        return nullptr;
    }
    return texture;
}

} // namespace celestia::render::webgpu
