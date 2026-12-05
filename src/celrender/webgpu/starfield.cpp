// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "starfield.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>

#include "context.h"
#include "buffer.h"
#include "rendertarget.h"
#include "starfieldshader.h"

namespace celestia::render::webgpu
{

namespace
{

struct Uniforms
{
    std::array<float, 16> clipFromWorld;
    std::array<float, 2> viewport;
    float pointRadius;
    float pointScale;
    float psfA;
    float psfB;
    float minimumRadiance;
    float padding{ 0.0f };
};

static_assert(sizeof(Uniforms) == 96);

} // namespace

bool
StarField::initialize(wgpu::TextureFormat colorFormat, std::uint32_t samples, std::string& error)
{
    error.clear();
    if ((samples != 1 && samples != 4) || !m_context.healthy())
    {
        error = "Invalid WebGPU star pipeline sample count or unhealthy device.";
        return false;
    }
    wgpu::ShaderSourceWGSL source;
    source.code = StarFieldShader;
    wgpu::ShaderModuleDescriptor shaderDescriptor;
    shaderDescriptor.nextInChain = &source;
    shaderDescriptor.label = "Celestia PSF stars";
    auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);

    wgpu::BindGroupLayoutEntry uniformEntry;
    uniformEntry.binding = 0;
    uniformEntry.visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
    uniformEntry.buffer.type = wgpu::BufferBindingType::Uniform;
    uniformEntry.buffer.minBindingSize = sizeof(Uniforms);
    wgpu::BindGroupLayoutDescriptor groupDescriptor;
    groupDescriptor.entryCount = 1;
    groupDescriptor.entries = &uniformEntry;
    auto groupLayout = m_context.device().CreateBindGroupLayout(&groupDescriptor);
    wgpu::PipelineLayoutDescriptor layoutDescriptor;
    layoutDescriptor.bindGroupLayoutCount = 1;
    layoutDescriptor.bindGroupLayouts = &groupLayout;
    auto layout = m_context.device().CreatePipelineLayout(&layoutDescriptor);

    std::array<wgpu::VertexAttribute, 5> attributes{};
    attributes[0] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(StarInstance, position), .shaderLocation = 0 };
    attributes[1] = { .format = wgpu::VertexFormat::Float32,
                      .offset = offsetof(StarInstance, peakRadiance), .shaderLocation = 1 };
    attributes[2] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(StarInstance, color), .shaderLocation = 2 };
    attributes[3] = { .format = wgpu::VertexFormat::Float32,
                      .offset = offsetof(StarInstance, alpha), .shaderLocation = 3 };
    attributes[4] = { .format = wgpu::VertexFormat::Float32,
                      .offset = offsetof(StarInstance, limbRadius), .shaderLocation = 4 };
    wgpu::VertexBufferLayout vertices;
    vertices.arrayStride = sizeof(StarInstance);
    vertices.stepMode = wgpu::VertexStepMode::Instance;
    vertices.attributeCount = attributes.size();
    vertices.attributes = attributes.data();
    wgpu::BlendState blend;
    blend.color.srcFactor = wgpu::BlendFactor::One;
    blend.color.dstFactor = wgpu::BlendFactor::One;
    blend.alpha.srcFactor = wgpu::BlendFactor::Zero;
    blend.alpha.dstFactor = wgpu::BlendFactor::One;
    wgpu::ColorTargetState target;
    target.format = colorFormat;
    target.blend = &blend;
    wgpu::ConstantEntry glow;
    glow.key = "glow";
    glow.value = 0.0;
    wgpu::FragmentState fragment;
    fragment.module = shader;
    fragment.entryPoint = "fs";
    fragment.constantCount = 1;
    fragment.constants = &glow;
    fragment.targetCount = 1;
    fragment.targets = &target;
    wgpu::DepthStencilState depth;
    depth.format = RenderTarget::DepthFormat;
    depth.depthWriteEnabled = false;
    depth.depthCompare = wgpu::CompareFunction::LessEqual;
    wgpu::RenderPipelineDescriptor descriptor;
    descriptor.label = "Celestia PSF cone";
    descriptor.layout = layout;
    descriptor.vertex.module = shader;
    descriptor.vertex.entryPoint = "vs";
    descriptor.vertex.bufferCount = 1;
    descriptor.vertex.buffers = &vertices;
    descriptor.vertex.constantCount = 1;
    descriptor.vertex.constants = &glow;
    descriptor.fragment = &fragment;
    descriptor.depthStencil = &depth;
    descriptor.multisample.count = samples;
    auto pointPipeline = m_context.device().CreateRenderPipeline(&descriptor);
    glow.value = 1.0;
    descriptor.label = "Celestia PSF glow";
    auto glowPipeline = m_context.device().CreateRenderPipeline(&descriptor);
    if (!m_context.healthy())
    {
        error = "Could not create the WebGPU star pipelines.";
        return false;
    }
    m_bindGroupLayout = std::move(groupLayout);
    m_pointPipeline = std::move(pointPipeline);
    m_glowPipeline = std::move(glowPipeline);
    return true;
}

bool
StarField::draw(const wgpu::RenderPassEncoder& pass, std::span<const StarInstance> stars,
                const Parameters& parameters, Mode mode, std::string& error) const
{
    error.clear();
    if (m_pointPipeline == nullptr || !m_context.healthy())
    {
        error = "The WebGPU star pipeline is not initialized or the device is unhealthy.";
        return false;
    }
    if (!std::isfinite(parameters.pointRadius) || parameters.pointRadius <= 0.0f ||
        !std::isfinite(parameters.pointScale) || parameters.pointScale <= 0.0f ||
        !std::isfinite(parameters.optimization) || parameters.optimization < 0.0f ||
        (mode == Mode::Glow && parameters.optimization == 0.0f) ||
        parameters.optimization >= std::numbers::pi_v<float> ||
        !std::isfinite(parameters.minimumRadiance) || parameters.minimumRadiance <= 0.0f ||
        !std::ranges::all_of(parameters.viewport, [](float x) { return std::isfinite(x) && x > 0; }) ||
        !std::ranges::all_of(parameters.clipFromWorld, [](float x) { return std::isfinite(x); }) ||
        stars.size() > std::numeric_limits<std::uint32_t>::max() ||
        stars.size_bytes() > m_context.limits().maxBufferSize)
    {
        error = "Invalid WebGPU star batch parameters.";
        return false;
    }
    if (stars.empty())
        return true;

    Uniforms uniforms{
        parameters.clipFromWorld, parameters.viewport,
        parameters.pointRadius, parameters.pointScale,
        parameters.optimization / parameters.pointRadius,
        parameters.pointRadius / (std::numbers::pi_v<float> - parameters.optimization),
        parameters.minimumRadiance,
    };
    // Each draw owns its uploads: queue writes to a reused buffer would change
    // earlier draws recorded into the same, not-yet-submitted command buffer.
    auto uniformBuffer = uploadBuffer(m_context, std::as_bytes(std::span(&uniforms, 1)),
                                      wgpu::BufferUsage::Uniform, error);
    if (uniformBuffer == nullptr)
        return false;
    auto instanceBuffer = uploadBuffer(m_context, std::as_bytes(stars), wgpu::BufferUsage::Vertex, error);
    if (instanceBuffer == nullptr)
        return false;
    wgpu::BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = uniformBuffer;
    entry.size = sizeof(Uniforms);
    wgpu::BindGroupDescriptor descriptor;
    descriptor.layout = m_bindGroupLayout;
    descriptor.entryCount = 1;
    descriptor.entries = &entry;
    auto group = m_context.device().CreateBindGroup(&descriptor);
    pass.SetPipeline(mode == Mode::Point ? m_pointPipeline : m_glowPipeline);
    pass.SetBindGroup(0, group);
    pass.SetVertexBuffer(0, instanceBuffer);
    pass.Draw(6, static_cast<std::uint32_t>(stars.size()));
    if (!m_context.healthy())
    {
        error = "WebGPU reported an error while drawing the star batch.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
