// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>

#include "bloom.h"
#include "render.h"
#include "starpipelineowner.h"

namespace celestia::render
{

template<class Params>
class StarBatch
{
public:
    void start(bool billboard)
    {
        m_next = 0;
        if (m_billboard != billboard)
        {
            m_billboard = billboard;
            m_storage.clear();
            m_pipelines = {};
        }
    }

    bool billboard() const { return m_billboard; }

    template<class Vertex, class Configure>
    void submit(Renderer& renderer, CelestiaGLProgram& program, const Params& params,
                const Vertex* vertices, int count, unsigned int capacity, Configure configure,
                const gpu::SampledTexture* texture = nullptr, const gpu::SamplerState* sampler = nullptr)
    {
        auto& owner = renderer.starPipelineOwner();
        // Recorded draws need distinct storage until submission. GL can stream
        // through the same buffers because each draw is consumed immediately.
        const auto index = owner.pass ? m_next++ : 0;
        if (index == m_storage.size())
        {
            auto& batch = m_storage.emplace_back();
            auto& device = renderer.device();
            using B = gpu::Buffer;
            using V = gpu::VertexObject;
            batch.vertices = device.createBuffer(B::Type::Vertex, capacity * sizeof(Vertex), B::Usage::Stream);
            batch.uniform = device.createBuffer(B::Type::Uniform, sizeof(Params), B::Usage::Stream);
            if (!batch.vertices || !batch.uniform)
                return;
            V vo;
            if (m_billboard)
            {
                if (!engine::initializeFullscreenQuad(device, vo))
                    return;
            }
            else
            {
                vo = device.createVertexObject(V::Primitive::Points);
                if (!vo.created())
                    return;
            }
            auto add = [&](int location, int components, std::size_t offset, bool color = false)
            {
                auto type = color ? V::DataType::UnsignedByte : V::DataType::Float;
                vo.addAttribute({ { location, components, type, color, sizeof(Vertex), offset, m_billboard }, batch.vertices });
            };
            configure(add);
            batch.vo = std::move(vo);
        }
        auto& batch = m_storage[index];
        if (!batch.vo.created())
            return;

        auto encoder = owner.pass ? nullptr : renderer.createCommandEncoder();
        auto* pass = encoder ? encoder->beginCurrentRenderPass() : owner.pass;
        if (!pass)
            return;
        draw(renderer, *pass, program, batch, params, std::as_bytes(std::span(vertices, count)), count, texture, sampler);
        if (encoder && pass->end())
            static_cast<void>(renderer.device().submit(encoder->finish()));
    }

private:
    struct Storage
    {
        gpu::Buffer::SharedPtr vertices;
        gpu::Buffer::SharedPtr uniform;
        std::optional<Params> uploaded;
        gpu::VertexObject vo;
    };

    void draw(Renderer& renderer, gpu::RenderPassEncoder& pass, CelestiaGLProgram& program,
              Storage& batch, const Params& params, std::span<const std::byte> vertices, int count,
              const gpu::SampledTexture* texture, const gpu::SamplerState* sampler)
    {
        const auto& owner = renderer.starPipelineOwner();
        const bool transparent = renderer.getTransparentBackground();
        const bool depth = owner.depthTest;
        auto& pipeline = m_pipelines[depth];
        if (!pipeline || pipeline->target != pass.targetLayout() || pipeline->transparentBackground != transparent)
        {
            pipeline = renderer.device().createRenderPipeline({
                program.shaderProgram(), batch.vo.layout(), pass.targetLayout(),
                { .blend = texture ? gpu::Blend::AdditiveAlpha : gpu::Blend::Additive, .depthTest = depth }, transparent });
        }
        if (!pipeline || !pass.setPipeline(*pipeline))
            return;
        if (texture && (!sampler || !pass.setTexture(0, *texture, *sampler)))
            return;

        auto upload = [&](gpu::Buffer& buffer, std::span<const std::byte> data)
        {
            if (owner.pass)
                buffer.setSubData(0, data);
            else
                buffer.setData(data, gpu::Buffer::Usage::Stream);
        };
        if (batch.uploaded != params)
        {
            upload(*batch.uniform, std::as_bytes(std::span{ &params, 1 }));
            batch.uploaded = params;
        }
        if (!pass.setUniformBuffer(Params::Slot, *batch.uniform))
            return;
        upload(*batch.vertices, vertices);
        batch.vo.setCount(m_billboard ? 4 : count);
        static_cast<void>(pass.draw(batch.vo, m_billboard ? count : 1));
    }

    std::vector<Storage> m_storage;
    std::size_t m_next{};
    bool m_billboard{};
    std::array<std::unique_ptr<gpu::RenderPipeline>, 2> m_pipelines;
};

} // namespace celestia::render
