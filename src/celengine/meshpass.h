// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <memory>
#include <vector>
#include <Eigen/Core>
#include <celrender/device.h>
#include "surfaceparams.h"

namespace celestia::engine
{

struct alignas(16) EmissiveParams
{
    static constexpr unsigned int Slot = 2;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> modelView, projection, mvp;
    Eigen::Vector4f diffuse, emission;
    Eigen::Vector2f pixel;
    float pointScale, exposure;
};

static_assert(sizeof(EmissiveParams) == 240);

struct MeshResources
{
    std::vector<std::unique_ptr<gpu::RenderPipeline>> pipelines, rejected;
    struct Pool
    {
        std::vector<gpu::Buffer::SharedPtr> pages;
        std::size_t next{};
    };
    std::array<Pool, 4> uniforms;
    std::unique_ptr<gpu::SamplerState> sampler, ringSampler;

    void beginFrame()
    {
        for (auto& pool : uniforms)
            pool.next = 0;
    }
};

struct MeshPass
{
    gpu::RenderPassEncoder& encoder;
    MeshResources& resources;
    gpu::PipelineState state;
    EmissiveParams params;
    std::array<const gpu::SampledTexture*, 5> textures{};
    SurfaceParams* surface{};
    const gpu::DataTexture* scattering{};
    const gpu::SampledTexture* ringShadow{};
    unsigned int textureCount{ 0 };
    std::size_t offset{};
    gpu::Buffer* buffer{};
    const gpu::RenderPipeline* boundPipeline{};
    bool dirty{ true };
    bool drawn{};
    bool incomplete{};
    bool billboard{ false };
    bool staticSizeAttribute{ false };

    bool bind(gpu::Device& device, unsigned int layout)
    {
        if (scattering && !encoder.setDataTexture(SurfaceParams::ScatteringSlot, *scattering))
            return false;
        if (ringShadow && (!resources.ringSampler || !encoder.setTexture(SurfaceParams::RingSlot, *ringShadow, *resources.ringSampler)))
            return false;
        for (unsigned int i = 0; i < textureCount; ++i)
        {
            if (!textures[i] || !resources.sampler || !encoder.setTexture(i, *textures[i], *resources.sampler))
                return false;
        }
        if (dirty)
        {
            const auto alignment = device.uniformBufferOffsetAlignment();
            const auto data = surface ? std::as_bytes(std::span{ surface, 1 }).first(SurfaceParams::size(layout))
                                      : std::as_bytes(std::span{ &params, 1 });
            const auto stride = (data.size() + alignment - 1) / alignment * alignment;
            constexpr std::size_t PageSize = 32;
            auto& pool = resources.uniforms[surface ? layout : 3];
            const auto page = pool.next / PageSize;
            if (page == pool.pages.size())
                pool.pages.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, stride * PageSize, gpu::Buffer::Usage::Stream));
            buffer = pool.pages[page].get();
            if (!buffer)
                return false;
            offset = (pool.next++ % PageSize) * stride;
            buffer->setSubData(offset, data);
            dirty = false;
        }
        return encoder.setUniformBuffer(surface ? SurfaceParams::Slot : EmissiveParams::Slot, *buffer, offset);
    }
};

} // namespace celestia::engine
