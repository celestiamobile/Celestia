// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "sprites.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

#include "buffer.h"
#include "context.h"
#include "rendertarget.h"
#include "spritesshader.h"
#include "texture.h"

namespace celestia::render::webgpu
{

namespace
{

template <std::size_t N>
bool finite(const std::array<float, N>& values)
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

} // namespace

std::unique_ptr<SpriteBatch>
SpriteBatch::create(Context& context, std::span<const SpriteInstance> instances, std::string& error)
{
    error.clear();
    if (instances.empty() || instances.size() > std::numeric_limits<std::uint32_t>::max() ||
        instances.size_bytes() > context.limits().maxBufferSize ||
        !std::ranges::all_of(instances, [](const auto& sprite)
        {
            return finite(sprite.position) && finite(sprite.color) &&
                std::isfinite(sprite.radius) && sprite.radius > 0 && sprite.color[3] >= 0 &&
                std::isfinite(sprite.density) && sprite.density >= 0 && sprite.density <= 1;
        }))
    {
        error = "Invalid WebGPU sprite positions, colors, radii, or batch size.";
        return nullptr;
    }
    auto result = std::unique_ptr<SpriteBatch>(new SpriteBatch());
    result->m_buffer = uploadBuffer(context, std::as_bytes(instances), wgpu::BufferUsage::Vertex, error);
    if (result->m_buffer == nullptr)
        return nullptr;
    result->m_size = static_cast<std::uint32_t>(instances.size());
    return result;
}

bool
SpritePipeline::initialize(const Options& options, std::string& error)
{
    error.clear();
    if ((options.samples != 1 && options.samples != 4) || !m_context.healthy())
    {
        error = "Invalid WebGPU sprite sample count or unhealthy device.";
        return false;
    }
    wgpu::ShaderSourceWGSL source;
    source.code = SpritesShader;
    wgpu::ShaderModuleDescriptor shaderDescriptor;
    shaderDescriptor.label = "Celestia world-sized sprites";
    shaderDescriptor.nextInChain = &source;
    auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);
    const std::array<wgpu::VertexAttribute, 4> attributes{
        wgpu::VertexAttribute{ .format = wgpu::VertexFormat::Float32x3,
                               .offset = offsetof(SpriteInstance, position), .shaderLocation = 0 },
        wgpu::VertexAttribute{ .format = wgpu::VertexFormat::Float32,
                               .offset = offsetof(SpriteInstance, radius), .shaderLocation = 1 },
        wgpu::VertexAttribute{ .format = wgpu::VertexFormat::Float32x4,
                               .offset = offsetof(SpriteInstance, color), .shaderLocation = 2 },
        wgpu::VertexAttribute{ .format = wgpu::VertexFormat::Float32,
                               .offset = offsetof(SpriteInstance, density), .shaderLocation = 3 },
    };
    wgpu::VertexBufferLayout vertices;
    vertices.arrayStride = sizeof(SpriteInstance);
    vertices.stepMode = wgpu::VertexStepMode::Instance;
    vertices.attributeCount = attributes.size();
    vertices.attributes = attributes.data();
    wgpu::BlendState blend;
    blend.color.srcFactor = wgpu::BlendFactor::SrcAlpha;
    blend.color.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
    blend.alpha.srcFactor = wgpu::BlendFactor::One;
    blend.alpha.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
    if (options.additive)
    {
        blend.color.dstFactor = wgpu::BlendFactor::One;
        blend.alpha.srcFactor = wgpu::BlendFactor::Zero;
        blend.alpha.dstFactor = wgpu::BlendFactor::One;
    }
    wgpu::ColorTargetState target;
    target.format = options.colorFormat;
    target.blend = &blend;
    wgpu::FragmentState fragment;
    fragment.module = shader;
    fragment.entryPoint = "fs";
    fragment.targetCount = 1;
    fragment.targets = &target;
    wgpu::DepthStencilState depth;
    depth.format = RenderTarget::DepthFormat;
    depth.depthWriteEnabled = false;
    depth.depthCompare = options.depthTest ? wgpu::CompareFunction::LessEqual : wgpu::CompareFunction::Always;
    wgpu::RenderPipelineDescriptor descriptor;
    descriptor.label = "Celestia world-sized sprites";
    descriptor.vertex.module = shader;
    descriptor.vertex.entryPoint = "vs";
    descriptor.vertex.bufferCount = 1;
    descriptor.vertex.buffers = &vertices;
    descriptor.fragment = &fragment;
    descriptor.depthStencil = &depth;
    descriptor.multisample.count = options.samples;
    auto pipeline = m_context.device().CreateRenderPipeline(&descriptor);
    if (!m_context.healthy())
    {
        error = "Could not initialize the WebGPU sprite pipeline.";
        return false;
    }
    m_pipeline = std::move(pipeline);
    return true;
}

bool
SpritePipeline::draw(const wgpu::RenderPassEncoder& pass, const SpriteBatch& batch, std::uint32_t count,
                      const Texture2D& texture, const Parameters& parameters, std::string& error) const
{
    error.clear();
    if (m_pipeline == nullptr || !m_context.healthy() || count > batch.size() ||
        !finite(parameters.clipFromView) || !finite(parameters.viewFromModel) || !finite(parameters.sprite) ||
        !finite(parameters.cluster) || !finite(parameters.raster) ||
        parameters.raster[0] < 0 || parameters.raster[1] < 0 ||
        ((parameters.raster[0] > 0) != (parameters.raster[1] > 0)) ||
        parameters.sprite[0] <= 0 || parameters.sprite[1] < 0 ||
        parameters.sprite[2] < 0 || parameters.sprite[3] < 0 ||
        parameters.cluster[0] < 0 || parameters.cluster[0] > 1 || parameters.cluster[1] < 0 ||
        (parameters.cluster[1] > 0 && (parameters.cluster[2] <= 0 || parameters.cluster[3] <= 0)))
    {
        error = "Invalid WebGPU sprite pipeline, count, transform, or fade parameters.";
        return false;
    }
    if (count == 0)
        return true;
    auto buffer = uploadUniforms(m_context, std::as_bytes(std::span(&parameters, 1)), error);
    if (buffer.buffer == nullptr)
        return false;
    std::array<wgpu::BindGroupEntry, 3> entries{};
    entries[0].binding = 0;
    entries[0].buffer = buffer.buffer;
    entries[0].offset = buffer.offset;
    entries[0].size = sizeof(Parameters);
    entries[1].binding = 1;
    entries[1].textureView = texture.view();
    entries[2].binding = 2;
    entries[2].sampler = texture.sampler();
    wgpu::BindGroupDescriptor descriptor;
    descriptor.layout = m_pipeline.GetBindGroupLayout(0);
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    auto group = m_context.device().CreateBindGroup(&descriptor);
    pass.SetPipeline(m_pipeline);
    pass.SetBindGroup(0, group);
    pass.SetVertexBuffer(0, batch.m_buffer);
    pass.Draw(6, count);
    if (!m_context.healthy())
    {
        error = "WebGPU sprite draw failed.";
        return false;
    }
    return true;
}

static_assert(sizeof(SpritePipeline::Parameters) == 176);

} // namespace celestia::render::webgpu
