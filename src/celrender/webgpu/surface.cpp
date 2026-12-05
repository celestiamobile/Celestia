// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "surface.h"

#include <algorithm>
#include <span>
#include <utility>

#include "context.h"

namespace celestia::render::webgpu
{

Surface::~Surface()
{
    if (m_configured)
        m_surface.Unconfigure();
}

bool
Surface::initialize(const wgpu::SurfaceDescriptor& descriptor, std::string& error)
{
    error.clear();
    if (m_surface != nullptr || !m_context.healthy())
    {
        error = "The WebGPU surface is already initialized or the device is unhealthy.";
        return false;
    }
    auto surface = m_context.instance().CreateSurface(&descriptor);
    wgpu::SurfaceCapabilities capabilities;
    if (surface == nullptr ||
        surface.GetCapabilities(m_context.adapter(), &capabilities) != wgpu::Status::Success)
    {
        error = "Could not query WebGPU surface capabilities for the selected adapter.";
        return false;
    }
    auto formats = std::span(capabilities.formats, capabilities.formatCount);
    auto format = wgpu::TextureFormat::Undefined;
    for (auto candidate : { wgpu::TextureFormat::BGRA8UnormSrgb,
                            wgpu::TextureFormat::RGBA8UnormSrgb })
    {
        if (std::ranges::find(formats, candidate) != formats.end())
        {
            format = candidate;
            break;
        }
    }
    auto modes = std::span(capabilities.presentModes, capabilities.presentModeCount);
    if (format == wgpu::TextureFormat::Undefined ||
        std::ranges::find(modes, wgpu::PresentMode::Fifo) == modes.end() ||
        capabilities.alphaModeCount == 0)
    {
        error = "The WebGPU surface requires an sRGB format and FIFO presentation.";
        return false;
    }
    if (!m_blitter.initialize(format, error))
        return false;
    m_surface = std::move(surface);
    m_configuration.device = m_context.device();
    m_configuration.format = format;
    m_configuration.presentMode = wgpu::PresentMode::Fifo;
    m_configuration.alphaMode = capabilities.alphaModes[0];
    return true;
}

bool
Surface::resize(std::uint32_t width, std::uint32_t height, std::string& error)
{
    error.clear();
    if (m_surface == nullptr || !m_context.healthy() ||
        width > m_context.limits().maxTextureDimension2D ||
        height > m_context.limits().maxTextureDimension2D)
    {
        error = "Cannot resize an uninitialized WebGPU surface, unhealthy device, or oversized surface.";
        return false;
    }
    if (m_configured && !m_needsReconfigure &&
        width == m_configuration.width && height == m_configuration.height)
        return true;
    m_configuration.width = width;
    m_configuration.height = height;
    if (width == 0 || height == 0)
    {
        if (m_configured)
            m_surface.Unconfigure();
        m_configured = false;
        return true;
    }
    m_surface.Configure(&m_configuration);
    m_configured = m_context.healthy();
    m_needsReconfigure = false;
    if (!m_configured)
        error = "Could not configure the WebGPU surface.";
    return m_configured;
}

Surface::PresentResult
Surface::present(const wgpu::TextureView& linearColor, std::string& error)
{
    return present(linearColor, {}, error);
}

Surface::PresentResult
Surface::present(const wgpu::TextureView& linearColor, const DisplayMapping& mapping, std::string& error)
{
    error.clear();
    if (m_surface == nullptr || !m_context.healthy())
    {
        error = "Cannot present an uninitialized WebGPU surface or unhealthy device.";
        return PresentResult::Error;
    }
    if (!m_configured)
        return PresentResult::Suspended;
    if (linearColor == nullptr)
    {
        error = "Cannot present a null WebGPU scene texture.";
        return PresentResult::Error;
    }
    if (m_needsReconfigure &&
        !resize(m_configuration.width, m_configuration.height, error))
        return PresentResult::Error;

    wgpu::SurfaceTexture frame;
    m_surface.GetCurrentTexture(&frame);
    switch (frame.status)
    {
    case wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal:
        break;
    case wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal:
        m_needsReconfigure = true;
        break;
    case wgpu::SurfaceGetCurrentTextureStatus::Timeout:
        return PresentResult::Retry;
    case wgpu::SurfaceGetCurrentTextureStatus::Outdated:
    case wgpu::SurfaceGetCurrentTextureStatus::Lost:
        m_needsReconfigure = true;
        return PresentResult::Retry;
    default:
        error = "Could not acquire a WebGPU surface texture (status " +
                std::to_string(static_cast<unsigned int>(frame.status)) + ").";
        return PresentResult::Error;
    }

    auto encoder = m_context.device().CreateCommandEncoder();
    if (!m_blitter.encode(encoder, linearColor, frame.texture.CreateView(), mapping, error))
        return PresentResult::Error;
    auto commands = encoder.Finish();
    m_context.queue().Submit(1, &commands);
    if (m_surface.Present() != wgpu::Status::Success || !m_context.healthy())
    {
        error = "WebGPU surface presentation failed.";
        return PresentResult::Error;
    }
    return PresentResult::Presented;
}

} // namespace celestia::render::webgpu
