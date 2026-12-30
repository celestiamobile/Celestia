// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <functional>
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

struct ShadowParams
{
    static constexpr unsigned int Slot = 2;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> mvp;
    Eigen::Vector4f mask;
};

static_assert(sizeof(ShadowParams) == 80);

struct MeshResources
{
    struct Pipelines
    {
        std::vector<std::unique_ptr<gpu::RenderPipeline>> ready, rejected;
    };
    std::unordered_map<const gpu::ShaderProgram*, Pipelines> pipelines;
    struct Pool
    {
        static constexpr std::size_t PageSize = 32;
        std::vector<gpu::Buffer::SharedPtr> pages;
        std::size_t next{};

        bool available() const
        {
            const auto page = next / PageSize;
            return page == pages.size() || pages[page];
        }
    };
    std::array<Pool, 24> uniforms;
    Pool casterUniforms;
    std::vector<std::unique_ptr<gpu::RenderTarget>> shadowMaps;
    std::size_t nextShadow{};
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
        nextShadow = 0;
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
    ShadowParams* caster{};
    bool localCaster{};
    std::function<const gpu::RenderTarget*()> prepareShadow{};
    const gpu::RenderTarget* shadowMap{};
    const LocalShadowParams* localShadow{};
    bool shadowUsed{};
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> shadowMatrix{};
    bool emissive{};
    const gpu::DataTexture* scattering{};
    const gpu::SampledTexture* ringShadow{};
    const gpu::SamplerState* ringSampler{};
    unsigned int textureCount{ 0 };
    std::size_t offset{};
    gpu::Buffer* buffer{};
    bool includesShadow{};
    const gpu::RenderPipeline* boundPipeline{};
    bool dirty{ true };
    bool drawn{};
    bool incomplete{};
    bool billboard{ false };
    bool staticSizeAttribute{ false };

    MeshResources::Pool& uniformPool(unsigned int layout, bool animated, bool shadowed) const
    {
        return caster ? resources.casterUniforms
                      : resources.uniforms[(shadowed ? (localShadow ? 16 : 8) : 0) +
                                           (animated ? 4 : 0) + (emissive ? 3 : layout)];
    }

    bool canReceiveShadow(unsigned int layout, bool animated) const
    {
        return (shadowMap || prepareShadow) &&
               ((!dirty && includesShadow) || uniformPool(layout, animated, true).available());
    }

    bool bind(gpu::Device& device, unsigned int layout, bool animated, bool receiveShadow)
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
        // The ordinary layout is a prefix of the shadowed layout. A pipeline
        // fallback can bind that prefix without another upload or allocation.
        if (dirty || (receiveShadow && !includesShadow))
        {
            const auto alignment = device.uniformBufferOffsetAlignment();
            const auto data = caster ? std::as_bytes(std::span{ caster, 1 })
                            : emissive ? std::as_bytes(std::span{ &params, 1 })
                                       : std::as_bytes(std::span{ &surface, 1 }).first(SurfaceParams::size(layout));
            const auto shadow = localShadow ? std::as_bytes(std::span{ localShadow, 1 })
                                            : std::as_bytes(std::span{ &shadowMatrix, 1 });
            const auto size = data.size() + (animated ? sizeof(node) : 0) + (receiveShadow ? shadow.size() : 0);
            const auto stride = (size + alignment - 1) / alignment * alignment;
            auto& pool = uniformPool(layout, animated, receiveShadow);
            const auto page = pool.next / pool.PageSize;
            if (page == pool.pages.size())
                pool.pages.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, stride * pool.PageSize, gpu::Buffer::Usage::Stream));
            if (!pool.pages[page])
                return false;
            if (receiveShadow && prepareShadow)
            {
                shadowMap = prepareShadow();
                prepareShadow = nullptr;
                if (!shadowMap)
                    return false;
            }
            buffer = pool.pages[page].get();
            offset = (pool.next++ % pool.PageSize) * stride;
            buffer->setSubData(offset, data);
            if (animated)
                buffer->setSubData(offset + data.size(), std::as_bytes(std::span{ &node, 1 }));
            if (receiveShadow)
                buffer->setSubData(offset + size - shadow.size(), shadow);
            includesShadow = receiveShadow;
            dirty = false;
        }
        if (receiveShadow && !encoder.setDepthTexture(*shadowMap))
            return false;
        const auto slot = caster ? ShadowParams::Slot : emissive ? EmissiveParams::Slot : SurfaceParams::Slot;
        return encoder.setUniformBuffer(slot, *buffer, offset);
    }
};

} // namespace celestia::engine
