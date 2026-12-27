// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>
#include <Eigen/Core>
#include <celrender/device.h>
#include "eclipsetexture.h"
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

struct NodeParams
{
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> transform;
    Eigen::Matrix<float, 4, 3, Eigen::DontAlign> normal;
};

static_assert(sizeof(NodeParams) == 112);

struct MeshResources
{
    struct Pipelines
    {
        std::vector<std::unique_ptr<gpu::RenderPipeline>> ready, rejected;
    };
    std::unordered_map<const gpu::ShaderProgram*, Pipelines> pipelines;
    struct Pool
    {
        std::vector<gpu::Buffer::SharedPtr> pages;
        std::size_t next{};
    };
    std::array<Pool, 8> uniforms;
    std::map<gpu::Sampler, std::unique_ptr<gpu::SamplerState>> samplers;
    std::optional<EclipseTexture> eclipseProfiles;

    const gpu::SamplerState* sampler(gpu::Device& device, const gpu::Sampler& desc)
    {
        auto [it, inserted] = samplers.try_emplace(desc);
        if (inserted)
            it->second = device.createSampler(desc);
        return it->second.get();
    }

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
    std::array<const gpu::SamplerState*, 5> samplers{};
    SurfaceParams surface{};
    NodeParams node{};
    bool emissive{};
    const gpu::DataTexture* scattering{};
    const gpu::SampledTexture* ringShadow{};
    const gpu::SamplerState* ringSampler{};
    unsigned int textureCount{ 0 };
    std::size_t offset{};
    gpu::Buffer* buffer{};
    const gpu::RenderPipeline* boundPipeline{};
    bool dirty{ true };
    bool drawn{};
    bool incomplete{};
    bool billboard{ false };
    bool staticSizeAttribute{ false };

    bool bind(gpu::Device& device, unsigned int layout, bool animated)
    {
        if (scattering && !encoder.setDataTexture(SurfaceParams::ScatteringSlot, *scattering))
            return false;
        if (ringShadow && (!ringSampler || !encoder.setTexture(SurfaceParams::RingSlot, *ringShadow, *ringSampler)))
            return false;
        for (unsigned int i = 0; i < textureCount; ++i)
        {
            if (!textures[i] || !samplers[i] || !encoder.setTexture(i, *textures[i], *samplers[i]))
                return false;
        }
        if (dirty)
        {
            const auto alignment = device.uniformBufferOffsetAlignment();
            const auto data = emissive ? std::as_bytes(std::span{ &params, 1 })
                                       : std::as_bytes(std::span{ &surface, 1 }).first(SurfaceParams::size(layout));
            const auto size = data.size() + (animated ? sizeof(node) : 0);
            const auto stride = (size + alignment - 1) / alignment * alignment;
            constexpr std::size_t PageSize = 32;
            auto& pool = resources.uniforms[(animated ? 4 : 0) + (emissive ? 3 : layout)];
            const auto page = pool.next / PageSize;
            if (page == pool.pages.size())
                pool.pages.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, stride * PageSize, gpu::Buffer::Usage::Stream));
            buffer = pool.pages[page].get();
            if (!buffer)
                return false;
            offset = (pool.next++ % PageSize) * stride;
            buffer->setSubData(offset, data);
            if (animated)
                buffer->setSubData(offset + data.size(), std::as_bytes(std::span{ &node, 1 }));
            dirty = false;
        }
        return encoder.setUniformBuffer(emissive ? EmissiveParams::Slot : SurfaceParams::Slot, *buffer, offset);
    }
};

} // namespace celestia::engine
