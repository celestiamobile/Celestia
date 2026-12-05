// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "buffer.h"

#include <algorithm>
#include <cstring>
#include <utility>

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

UniformArena::UniformArena(Context& context) :
    m_context(context), m_previous(context.m_uniformArena)
{
    context.m_uniformArena = this;
}

UniformArena::~UniformArena()
{
    finish();
}

void
UniformArena::finish()
{
    if (m_finished)
        return;
    for (auto& chunk : m_chunks)
        m_context.queue().WriteBuffer(chunk.buffer, 0, chunk.data.data(), chunk.used);
    m_context.m_uniformArena = m_previous;
    m_finished = true;
}

bool
UniformArena::submit(const wgpu::CommandBuffer& commands, std::string& error)
{
    error.clear();
    if (m_submitted || commands == nullptr || !m_context.healthy())
    {
        error = "Cannot submit a reused WebGPU uniform arena, invalid commands, or unhealthy device.";
        return false;
    }
    finish();
    m_context.queue().Submit(1, &commands);
    // Queue writes for later arenas follow this submission, including with frames in flight.
    for (auto& chunk : m_chunks)
    {
        if (chunk.data.size() <= 1048576 && m_context.m_uploadBuffers.size() < 16)
            m_context.m_uploadBuffers.emplace_back(std::move(chunk.buffer), std::move(chunk.data));
    }
    m_chunks.clear();
    m_submitted = true;
    return true;
}

BufferSlice
UniformArena::upload(std::span<const std::byte> data, std::string& error)
{
    return allocate(data, m_context.limits().maxUniformBufferBindingSize, error);
}

BufferSlice
UniformArena::uploadVertices(std::span<const std::byte> data, std::string& error)
{
    return allocate(data, m_context.limits().maxBufferSize, error);
}

BufferSlice
UniformArena::allocate(std::span<const std::byte> data, std::uint64_t limit, std::string& error)
{
    error.clear();
    if (m_finished || data.empty() || data.size() % 4 != 0 ||
        data.size() > limit || !m_context.healthy())
    {
        error = "Invalid WebGPU uniform arena upload or unhealthy device.";
        return {};
    }
    std::uint64_t alignment = m_context.limits().minUniformBufferOffsetAlignment;
    std::uint64_t size = (data.size() + alignment - 1) / alignment * alignment;
    if (size > m_context.limits().maxBufferSize)
    {
        error = "Aligned WebGPU arena upload exceeds the device buffer limit.";
        return {};
    }
    if (m_chunks.empty() || size > m_chunks.back().data.size() - m_chunks.back().used)
    {
        auto& available = m_context.m_uploadBuffers;
        auto recycled = std::find_if(available.begin(), available.end(),
                                     [size](const auto& chunk) { return chunk.second.size() >= size; });
        if (recycled != available.end())
        {
            m_chunks.push_back({ std::move(recycled->first), std::move(recycled->second) });
            available.erase(recycled);
        }
        else
        {
            wgpu::BufferDescriptor descriptor;
            descriptor.label = "Celestia command upload arena";
            descriptor.size = std::min<std::uint64_t>((size + 65535) / 65536 * 65536,
                                                       m_context.limits().maxBufferSize);
            descriptor.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::Vertex |
                wgpu::BufferUsage::CopyDst;
            auto buffer = m_context.device().CreateBuffer(&descriptor);
            if (buffer == nullptr || !m_context.healthy())
            {
                error = "Could not create the WebGPU uniform arena.";
                return {};
            }
            m_chunks.push_back({ std::move(buffer), std::vector<std::byte>(descriptor.size) });
        }
    }
    auto& chunk = m_chunks.back();
    auto offset = chunk.used;
    std::memcpy(chunk.data.data() + offset, data.data(), data.size());
    chunk.used += size;
    return { chunk.buffer, offset };
}

BufferSlice
uploadUniforms(Context& context, std::span<const std::byte> data, std::string& error)
{
    if (auto* arena = context.uniformArena(); arena != nullptr)
        return arena->upload(data, error);
    return { uploadBuffer(context, data, wgpu::BufferUsage::Uniform, error), 0 };
}

BufferSlice
uploadVertices(Context& context, std::span<const std::byte> data, std::string& error)
{
    if (auto* arena = context.uniformArena(); arena != nullptr)
        return arena->uploadVertices(data, error);
    return { uploadBuffer(context, data, wgpu::BufferUsage::Vertex, error), 0 };
}

} // namespace celestia::render::webgpu
