// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "lines.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

#include "buffer.h"
#include "context.h"
#include "rendertarget.h"
#include "linesshader.h"

namespace celestia::render::webgpu
{

namespace
{

struct Uniforms
{
    std::array<float, 16> clipFromWorld;
    std::array<float, 2> viewport;
    float width;
    float padding{ 0 };
};

static_assert(sizeof(Uniforms) == 80);

template <std::size_t N>
bool finite(const std::array<float, N>& values)
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

} // namespace

bool
LinePipeline::initialize(const Options& options, std::string& error)
{
    error.clear();
    if ((options.samples != 1 && options.samples != 4) || !m_context.healthy())
    {
        error = "Invalid WebGPU line pipeline sample count or unhealthy device.";
        return false;
    }
    wgpu::ShaderSourceWGSL source;
    source.code = LinesShader;
    wgpu::ShaderModuleDescriptor shaderDescriptor;
    shaderDescriptor.label = "Celestia antialiased lines";
    shaderDescriptor.nextInChain = &source;
    auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);
    std::array<wgpu::VertexAttribute, 4> attributes{};
    attributes[0] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(LineSegment, start), .shaderLocation = 0 };
    attributes[1] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(LineSegment, end), .shaderLocation = 1 };
    attributes[2] = { .format = wgpu::VertexFormat::Float32x4,
                      .offset = offsetof(LineSegment, color), .shaderLocation = 2 };
    attributes[3] = { .format = wgpu::VertexFormat::Float32x2,
                      .offset = offsetof(LineSegment, opacity), .shaderLocation = 3 };
    wgpu::VertexBufferLayout vertices;
    vertices.arrayStride = sizeof(LineSegment);
    vertices.stepMode = wgpu::VertexStepMode::Instance;
    vertices.attributeCount = attributes.size();
    vertices.attributes = attributes.data();
    wgpu::BlendState blend;
    blend.color.srcFactor = wgpu::BlendFactor::SrcAlpha;
    blend.color.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
    blend.alpha.srcFactor = wgpu::BlendFactor::One;
    blend.alpha.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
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
    depth.depthWriteEnabled = options.depthWrite;
    depth.depthCompare = options.depthTest ? wgpu::CompareFunction::LessEqual : wgpu::CompareFunction::Always;
    wgpu::RenderPipelineDescriptor descriptor;
    descriptor.label = "Celestia antialiased lines";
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
        error = "Could not initialize the WebGPU line pipeline.";
        return false;
    }
    m_pipeline = std::move(pipeline);
    return true;
}

bool
LinePipeline::draw(const wgpu::RenderPassEncoder& pass, std::span<const LineSegment> lines,
                    const Parameters& parameters, std::string& error) const
{
    error.clear();
    if (m_pipeline == nullptr || !m_context.healthy() ||
        !finite(parameters.clipFromWorld) || !finite(parameters.viewport) ||
        parameters.viewport[0] <= 0 || parameters.viewport[1] <= 0 ||
        !std::isfinite(parameters.width) || parameters.width <= 0 ||
        lines.size() > std::numeric_limits<std::uint32_t>::max() ||
        lines.size_bytes() > m_context.limits().maxBufferSize ||
        !std::ranges::all_of(lines, [](const auto& line)
        {
            return finite(line.start) && finite(line.end) && finite(line.color) && finite(line.opacity) &&
                   line.color[3] >= 0 && line.color[3] <= 1 &&
                   std::ranges::all_of(line.opacity, [](float value) { return value >= 0 && value <= 1; });
        }))
    {
        error = "Invalid WebGPU line pipeline, batch, or raster parameters.";
        return false;
    }
    if (lines.empty())
        return true;
    Uniforms uniforms{ parameters.clipFromWorld, parameters.viewport, parameters.width };
    auto uniformBuffer = uploadUniforms(m_context, std::as_bytes(std::span(&uniforms, 1)), error);
    if (uniformBuffer.buffer == nullptr)
        return false;
    auto instanceBuffer = uploadVertices(m_context, std::as_bytes(lines), error);
    if (instanceBuffer.buffer == nullptr)
        return false;
    wgpu::BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = uniformBuffer.buffer;
    entry.offset = uniformBuffer.offset;
    entry.size = sizeof(Uniforms);
    wgpu::BindGroupDescriptor descriptor;
    descriptor.layout = m_pipeline.GetBindGroupLayout(0);
    descriptor.entryCount = 1;
    descriptor.entries = &entry;
    auto group = m_context.device().CreateBindGroup(&descriptor);
    pass.SetPipeline(m_pipeline);
    pass.SetBindGroup(0, group);
    pass.SetVertexBuffer(0, instanceBuffer.buffer, instanceBuffer.offset, lines.size_bytes());
    pass.Draw(6, static_cast<std::uint32_t>(lines.size()));
    if (!m_context.healthy())
    {
        error = "WebGPU line draw failed.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
