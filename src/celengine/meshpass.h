// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <memory>
#include <vector>
#include <Eigen/Core>
#include <celrender/device.h>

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
    std::vector<std::unique_ptr<gpu::RenderPipeline>> pipelines;
    gpu::Buffer::SharedPtr uniform;
    std::unique_ptr<gpu::SamplerState> sampler;
    std::size_t next{}, capacity{};
};

struct MeshPass
{
    gpu::RenderPassEncoder& encoder;
    MeshResources& resources;
    gpu::PipelineState state;
    EmissiveParams params;
    std::array<const gpu::SampledTexture*, 2> textures{};
    unsigned int textureCount{ 0 };
    std::size_t offset{};
    const gpu::RenderPipeline* boundPipeline{};
    bool dirty{ true };
    bool billboard{ false };
    bool staticSizeAttribute{ false };

    bool bind(gpu::Device& device)
    {
        for (unsigned int i = 0; i < textureCount; ++i)
        {
            if (!textures[i] || !resources.sampler || !encoder.setTexture(i, *textures[i], *resources.sampler))
                return false;
        }
        auto& buffer = resources.uniform;
        if (dirty)
        {
            const auto alignment = device.uniformBufferOffsetAlignment();
            const auto stride = (sizeof(params) + alignment - 1) / alignment * alignment;
            if (resources.next == resources.capacity)
            {
                resources.capacity = resources.capacity ? 2 * resources.capacity : 32;
                buffer = device.createBuffer(gpu::Buffer::Type::Uniform, stride * resources.capacity,
                                             gpu::Buffer::Usage::Stream);
            }
            if (!buffer)
                return false;
            offset = resources.next++ * stride;
            buffer->setSubData(offset, std::as_bytes(std::span{ &params, 1 }));
            dirty = false;
        }
        return encoder.setUniformBuffer(EmissiveParams::Slot, *buffer, offset);
    }
};

} // namespace celestia::engine
