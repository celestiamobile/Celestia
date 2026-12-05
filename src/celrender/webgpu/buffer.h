// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;

wgpu::Buffer uploadBuffer(Context&, std::span<const std::byte>, wgpu::BufferUsage, std::string& error);

struct BufferSlice
{
    wgpu::Buffer buffer;
    std::uint64_t offset{ 0 };
};

class UniformArena
{
public:
    explicit UniformArena(Context&);
    ~UniformArena();
    UniformArena(const UniformArena&) = delete;
    UniformArena& operator=(const UniformArena&) = delete;

    BufferSlice upload(std::span<const std::byte>, std::string& error);
    BufferSlice uploadVertices(std::span<const std::byte>, std::string& error);
    // Flush all slices before submitting commands that use them.
    void finish();
    // Recycle slices only after their last command buffer has been submitted.
    bool submit(const wgpu::CommandBuffer&, std::string& error);

private:
    BufferSlice allocate(std::span<const std::byte>, std::uint64_t limit, std::string& error);
    struct Chunk
    {
        wgpu::Buffer buffer;
        std::vector<std::byte> data;
        std::uint64_t used{ 0 };
    };
    Context& m_context;
    UniformArena* m_previous;
    std::vector<Chunk> m_chunks;
    bool m_finished{ false };
    bool m_submitted{ false };
};

BufferSlice uploadUniforms(Context&, std::span<const std::byte>, std::string& error);
BufferSlice uploadVertices(Context&, std::span<const std::byte>, std::string& error);

} // namespace celestia::render::webgpu
