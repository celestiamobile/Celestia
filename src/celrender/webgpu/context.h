// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>
#include <span>
#include <webgpu/webgpu_cpp.h>

namespace celestia::webgpu
{

struct Context
{
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;

    static std::optional<Context> create(wgpu::BackendType = wgpu::BackendType::Undefined);

    // Use this instance for both the initial surface and adapter request.
    // External instances must also enable TimedWaitAny.
    static wgpu::Instance createInstance();
    static std::optional<Context> create(wgpu::Instance, const wgpu::Surface&,
                                         wgpu::BackendType = wgpu::BackendType::Undefined,
                                         std::span<const wgpu::FeatureName> features = {});
};

std::optional<wgpu::SurfaceConfiguration> surfaceConfiguration(const wgpu::Surface&, const wgpu::Adapter&);

} // namespace celestia::webgpu
