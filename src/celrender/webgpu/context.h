// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>
#include <webgpu/webgpu_cpp.h>

namespace celestia::webgpu
{

struct Context
{
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;

    static std::optional<Context> create(wgpu::BackendType = wgpu::BackendType::Undefined);
};

} // namespace celestia::webgpu
