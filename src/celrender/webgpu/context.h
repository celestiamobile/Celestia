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
#include <string>
#include <utility>
#include <vector>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class UniformArena;

class Context
{
public:
    struct Options
    {
#ifdef __APPLE__
        wgpu::BackendType backend{ wgpu::BackendType::Metal };
#else
        wgpu::BackendType backend{ wgpu::BackendType::Undefined };
#endif
        wgpu::PowerPreference powerPreference{ wgpu::PowerPreference::HighPerformance };
        bool enableBCCompression{ true };
        bool enableDualSourceBlending{ true };
        bool dumpShaders{ false };
    };

    static std::unique_ptr<Context> create(const Options&, std::string& error);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    const wgpu::Instance& instance() const { return m_instance; }
    const wgpu::Adapter& adapter() const { return m_adapter; }
    const wgpu::Device& device() const { return m_device; }
    const wgpu::Queue& queue() const { return m_queue; }
    const std::string& adapterName() const { return m_adapterName; }
    wgpu::BackendType backend() const { return m_backend; }
    const wgpu::Limits& limits() const { return m_limits; }
    UniformArena* uniformArena() const { return m_uniformArena; }
    bool linearRendering() const { return m_linearRendering; }
    // Select before creating scene, material, or overlay resources.
    void setLinearRendering(bool linear) { m_linearRendering = linear; }

    bool wait(wgpu::Future, std::string& error) const;
    bool healthy() const;
    std::vector<std::string> takeErrors();

private:
    friend class UniformArena;
    struct Diagnostics;
    Context();

    std::shared_ptr<Diagnostics> m_diagnostics;
    wgpu::Instance m_instance;
    wgpu::Adapter m_adapter;
    wgpu::Device m_device;
    wgpu::Queue m_queue;
    wgpu::Limits m_limits{};
    std::string m_adapterName;
    wgpu::BackendType m_backend{ wgpu::BackendType::Undefined };
    UniformArena* m_uniformArena{ nullptr };
    bool m_linearRendering{ true };
    std::vector<std::pair<wgpu::Buffer, std::vector<std::byte>>> m_uploadBuffers;
};

} // namespace celestia::render::webgpu
