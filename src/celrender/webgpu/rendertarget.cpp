// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "rendertarget.h"

#include <cstring>
#include <memory>
#include <utility>

#include "context.h"

namespace celestia::render::webgpu
{

bool
RenderTarget::resize(std::uint32_t width, std::uint32_t height, std::uint32_t samples,
                     std::string& error, wgpu::TextureFormat format)
{
    error.clear();
    if (width == 0 || height == 0 ||
        width > m_context.limits().maxTextureDimension2D ||
        height > m_context.limits().maxTextureDimension2D ||
        (samples != 1 && samples != 4) ||
        (format != ColorFormat && format != wgpu::TextureFormat::RGBA16Float &&
         format != wgpu::TextureFormat::RGBA8UnormSrgb))
    {
        error = "Invalid WebGPU render target dimensions or sample count.";
        return false;
    }
    if (!m_context.healthy())
    {
        error = "The WebGPU device is not healthy.";
        return false;
    }
    if (width == m_width && height == m_height && samples == m_samples && format == m_format)
        return true;

    wgpu::TextureDescriptor descriptor;
    descriptor.label = "Celestia resolved color";
    descriptor.size = { width, height, 1 };
    descriptor.format = format;
    descriptor.usage = wgpu::TextureUsage::RenderAttachment |
                       wgpu::TextureUsage::TextureBinding |
                       wgpu::TextureUsage::CopySrc;
    auto color = m_context.device().CreateTexture(&descriptor);
    auto colorView = color.CreateView();

    wgpu::Texture multisampleColor;
    wgpu::TextureView multisampleView;
    descriptor.sampleCount = samples;
    descriptor.usage = wgpu::TextureUsage::RenderAttachment;
    if (samples > 1)
    {
        descriptor.label = "Celestia multisample color";
        multisampleColor = m_context.device().CreateTexture(&descriptor);
        multisampleView = multisampleColor.CreateView();
    }
    descriptor.label = "Celestia depth";
    descriptor.format = DepthFormat;
    descriptor.usage |= wgpu::TextureUsage::TextureBinding;
    auto depth = m_context.device().CreateTexture(&descriptor);
    auto depthView = depth.CreateView();
    if (!m_context.healthy())
    {
        error = "Could not allocate WebGPU render target attachments.";
        return false;
    }

    m_color = std::move(color);
    m_colorView = std::move(colorView);
    m_multisampleColor = std::move(multisampleColor);
    m_multisampleView = std::move(multisampleView);
    m_depth = std::move(depth);
    m_depthView = std::move(depthView);
    m_width = width;
    m_height = height;
    m_samples = samples;
    m_format = format;
    return true;
}

wgpu::RenderPassEncoder
RenderTarget::beginPass(const wgpu::CommandEncoder& encoder, const wgpu::Color& clear,
                        bool clearAttachments, bool clearDepth, bool attachDepth,
                        const wgpu::TextureView& depthOverride, bool readOnlyDepth) const
{
    wgpu::RenderPassColorAttachment color;
    color.view = m_samples > 1 ? m_multisampleView : m_colorView;
    color.resolveTarget = m_samples > 1 ? m_colorView : nullptr;
    color.loadOp = clearAttachments ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
    color.storeOp = wgpu::StoreOp::Store;
    color.clearValue = clear;
    wgpu::RenderPassDepthStencilAttachment depth;
    depth.view = depthOverride != nullptr ? depthOverride : m_depthView;
    depth.depthReadOnly = readOnlyDepth;
    depth.depthLoadOp = readOnlyDepth ? wgpu::LoadOp::Undefined :
                        clearAttachments || clearDepth ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
    depth.depthStoreOp = readOnlyDepth ? wgpu::StoreOp::Undefined : wgpu::StoreOp::Store;
    depth.depthClearValue = 1.0f;
    wgpu::RenderPassDescriptor descriptor;
    descriptor.label = "Celestia scene";
    descriptor.colorAttachmentCount = 1;
    descriptor.colorAttachments = &color;
    descriptor.depthStencilAttachment = attachDepth ? &depth : nullptr;
    return encoder.BeginRenderPass(&descriptor);
}

bool
RenderTarget::readPixels(std::vector<std::byte>& pixels, std::string& error) const
{
    error.clear();
    pixels.clear();
    if (m_color == nullptr || !m_context.healthy())
    {
        error = "Cannot read an uninitialized WebGPU render target or unhealthy device.";
        return false;
    }
    constexpr std::uint32_t alignment = 256;
    std::uint32_t rowBytes = m_width * (m_format == wgpu::TextureFormat::RGBA16Float ? 8 : 4);
    std::uint32_t paddedRowBytes = (rowBytes + alignment - 1) & ~(alignment - 1);
    std::size_t bufferSize = static_cast<std::size_t>(paddedRowBytes) * m_height;
    if (bufferSize > m_context.limits().maxBufferSize)
    {
        error = "WebGPU readback exceeds the maximum buffer size.";
        return false;
    }
    wgpu::BufferDescriptor descriptor;
    descriptor.label = "Celestia pixel readback";
    descriptor.size = bufferSize;
    descriptor.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    auto buffer = m_context.device().CreateBuffer(&descriptor);
    auto encoder = m_context.device().CreateCommandEncoder();
    wgpu::TexelCopyTextureInfo source;
    source.texture = m_color;
    wgpu::TexelCopyBufferInfo destination;
    destination.buffer = buffer;
    destination.layout.bytesPerRow = paddedRowBytes;
    destination.layout.rowsPerImage = m_height;
    wgpu::Extent3D extent{ m_width, m_height, 1 };
    encoder.CopyTextureToBuffer(&source, &destination, &extent);
    auto commands = encoder.Finish();
    m_context.queue().Submit(1, &commands);

    struct MapResult
    {
        bool success{ false };
        std::string error;
    };
    auto result = std::make_shared<MapResult>();
    auto future = buffer.MapAsync(
        wgpu::MapMode::Read, 0, bufferSize, wgpu::CallbackMode::WaitAnyOnly,
        [result](wgpu::MapAsyncStatus status, wgpu::StringView message)
        {
            result->success = status == wgpu::MapAsyncStatus::Success;
            if (!result->success && message.data != nullptr)
                result->error = std::string(std::string_view(message));
        });
    if (!m_context.wait(future, error))
    {
        buffer.Destroy();
        return false;
    }
    if (!result->success)
    {
        error = "WebGPU pixel readback failed: " + result->error;
        return false;
    }
    auto* data = static_cast<const std::byte*>(buffer.GetConstMappedRange(0, bufferSize));
    if (data == nullptr)
    {
        error = "WebGPU pixel readback returned no mapped data.";
        buffer.Unmap();
        return false;
    }
    pixels.resize(static_cast<std::size_t>(rowBytes) * m_height);
    for (std::uint32_t row = 0; row < m_height; ++row)
        std::memcpy(pixels.data() + static_cast<std::size_t>(row) * rowBytes,
                    data + static_cast<std::size_t>(row) * paddedRowBytes, rowBytes);
    buffer.Unmap();
    if (!m_context.healthy())
    {
        error = "WebGPU reported an error during pixel readback.";
        pixels.clear();
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
