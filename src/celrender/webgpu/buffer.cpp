// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "buffer.h"

#include <cstring>

#include "context.h"

namespace celestia::render::webgpu
{

wgpu::Buffer
uploadBuffer(Context& context, std::span<const std::byte> data, wgpu::BufferUsage usage,
              std::string& error)
{
    error.clear();
    if (data.empty() || data.size() % 4 != 0 ||
        data.size() > context.limits().maxBufferSize || !context.healthy())
    {
        error = "Invalid WebGPU buffer upload size or unhealthy device.";
        return nullptr;
    }
    wgpu::BufferDescriptor descriptor;
    descriptor.label = "Celestia immutable buffer upload";
    descriptor.size = data.size();
    descriptor.usage = usage;
    descriptor.mappedAtCreation = true;
    auto buffer = context.device().CreateBuffer(&descriptor);
    auto* mapped = buffer.GetMappedRange(0, data.size());
    if (mapped == nullptr)
    {
        error = "Could not map the WebGPU upload buffer.";
        return nullptr;
    }
    std::memcpy(mapped, data.data(), data.size());
    buffer.Unmap();
    if (!context.healthy())
    {
        error = "WebGPU buffer upload failed.";
        return nullptr;
    }
    return buffer;
}

} // namespace celestia::render::webgpu
