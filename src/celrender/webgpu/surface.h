// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <string>

#include <webgpu/webgpu_cpp.h>

#include "blit.h"

namespace celestia::render::webgpu
{

class Context;

class Surface
{
public:
    enum class PresentResult { Presented, Suspended, Retry, Error };

    explicit Surface(Context& context) : m_context(context), m_blitter(context) {}
    ~Surface();
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    bool initialize(const wgpu::SurfaceDescriptor&, std::string& error);
    bool resize(std::uint32_t width, std::uint32_t height, std::string& error);
    PresentResult present(const wgpu::TextureView& linearColor, std::string& error);
    PresentResult present(const wgpu::TextureView& linearColor, const DisplayMapping&, std::string& error);
    wgpu::TextureFormat format() const { return m_configuration.format; }
    std::uint32_t width() const { return m_configuration.width; }
    std::uint32_t height() const { return m_configuration.height; }

private:
    Context& m_context;
    wgpu::Surface m_surface;
    wgpu::SurfaceConfiguration m_configuration;
    TextureBlitter m_blitter;
    bool m_configured{ false };
    bool m_needsReconfigure{ false };
};

} // namespace celestia::render::webgpu
