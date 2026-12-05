// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "blit.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

#include "buffer.h"
#include "context.h"
#include "rendertarget.h"

namespace celestia::render::webgpu
{

namespace
{

constexpr char BlitShader[] = R"wgsl(
@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var filtering: sampler;
struct Mapping {
    curve: u32,
    exposure: f32,
    screenRatio: f32,
    flags: u32,
}
@group(0) @binding(2) var<uniform> mapping: Mapping;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) intensity: f32,
}

@vertex
fn vs(@builtin(vertex_index) index: u32) -> Vertex {
    let positions = array<vec2f, 3>(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    var result: Vertex;
    result.position = vec4f(positions[index], 0, 1);
    result.uv = positions[index] * vec2f(0.5, -0.5) + vec2f(0.5);
    result.intensity = 1;
    return result;
}

@vertex
fn vsWarp(@location(0) position: vec2f, @location(1) uv: vec2f,
          @location(2) intensity: f32) -> Vertex {
    var result: Vertex;
    result.position = vec4f(position.x * mapping.screenRatio, position.y, 0, 1);
    result.uv = vec2f(uv.x * mapping.screenRatio + 0.5 - mapping.screenRatio * 0.5, 1 - uv.y);
    result.intensity = intensity;
    return result;
}

@fragment
fn fs(vertex: Vertex) -> @location(0) vec4f {
    var color = textureSample(source, filtering, vertex.uv);
    if mapping.curve != 0u {
        var x = mapping.exposure * clamp(color.rgb, vec3f(0), vec3f(65504));
        x = select(vec3f(0), x, x == x);
        switch mapping.curve {
            case 1u: { color = vec4f(vec3f(1) - exp(-x), color.a); }
            case 2u: {
                color = vec4f(clamp((x * (2.51 * x + 0.03)) /
                                   (x * (2.43 * x + 0.59) + 0.14), vec3f(0), vec3f(1)), color.a);
            }
            case 3u: { color = vec4f(x / (vec3f(1) + x), color.a); }
            default: {}
        }
    }
    if (mapping.flags & 1u) != 0u {
        color = vec4f(color.rgb * vertex.intensity, 1);
    }
    if (mapping.flags & 2u) != 0u {
        let value = clamp(color.rgb, vec3f(0), vec3f(1));
        color = vec4f(select(pow((value + 0.055) / 1.055, vec3f(2.4)),
                             value / 12.92, value <= vec3f(0.04045)), color.a);
    }
    return color;
}
)wgsl";

} // namespace

bool
TextureBlitter::initialize(wgpu::TextureFormat format, std::string& error, std::uint32_t samples)
{
    if (!initializePipeline(format, error, samples, false))
        return false;
    m_vertices = nullptr;
    m_indices = nullptr;
    m_indexCount = 0;
    return true;
}

bool
TextureBlitter::initializeWarped(wgpu::TextureFormat format, std::span<const WarpVertex> vertices,
                                 std::span<const std::uint32_t> indices, std::string& error,
                                 std::uint32_t samples)
{
    error.clear();
    if (vertices.empty() || indices.empty() || indices.size() % 3 != 0 ||
        indices.size() > std::numeric_limits<std::uint32_t>::max() ||
        !std::ranges::all_of(indices, [&](auto index) { return index < vertices.size(); }) ||
        !std::ranges::all_of(vertices, [](const WarpVertex& vertex)
        {
            return std::ranges::all_of(vertex.position, [](float value) { return std::isfinite(value); }) &&
                   std::ranges::all_of(vertex.uv, [](float value) { return std::isfinite(value); }) &&
                   std::isfinite(vertex.intensity) && vertex.intensity >= 0 && vertex.intensity <= 1;
        }))
    {
        error = "Invalid WebGPU presentation warp mesh vertices or triangle indices.";
        return false;
    }
    auto vertexBuffer = uploadBuffer(m_context, std::as_bytes(vertices), wgpu::BufferUsage::Vertex, error);
    if (vertexBuffer == nullptr)
        return false;
    auto indexBuffer = uploadBuffer(m_context, std::as_bytes(indices), wgpu::BufferUsage::Index, error);
    if (indexBuffer == nullptr || !initializePipeline(format, error, samples, true))
        return false;
    m_vertices = std::move(vertexBuffer);
    m_indices = std::move(indexBuffer);
    m_indexCount = static_cast<std::uint32_t>(indices.size());
    return true;
}

bool
TextureBlitter::initializePipeline(wgpu::TextureFormat format, std::string& error,
                                   std::uint32_t samples, bool warped)
{
    error.clear();
    if (!m_context.healthy() || (samples != 1 && samples != 4))
    {
        error = "Cannot initialize a WebGPU texture blitter with invalid samples or an unhealthy device.";
        return false;
    }
    wgpu::ShaderSourceWGSL source;
    source.code = BlitShader;
    wgpu::ShaderModuleDescriptor shaderDescriptor;
    shaderDescriptor.label = "Celestia texture blit";
    shaderDescriptor.nextInChain = &source;
    auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);
    wgpu::ColorTargetState target;
    target.format = format;
    wgpu::FragmentState fragment;
    fragment.module = shader;
    fragment.entryPoint = "fs";
    fragment.targetCount = 1;
    fragment.targets = &target;
    wgpu::RenderPipelineDescriptor descriptor;
    descriptor.label = "Celestia filtered texture blit";
    descriptor.vertex.module = shader;
    descriptor.vertex.entryPoint = warped ? "vsWarp" : "vs";
    std::array<wgpu::VertexAttribute, 3> attributes{};
    attributes[0].shaderLocation = 0;
    attributes[0].format = wgpu::VertexFormat::Float32x2;
    attributes[0].offset = offsetof(WarpVertex, position);
    attributes[1].shaderLocation = 1;
    attributes[1].format = wgpu::VertexFormat::Float32x2;
    attributes[1].offset = offsetof(WarpVertex, uv);
    attributes[2].shaderLocation = 2;
    attributes[2].format = wgpu::VertexFormat::Float32;
    attributes[2].offset = offsetof(WarpVertex, intensity);
    wgpu::VertexBufferLayout layout;
    layout.arrayStride = sizeof(WarpVertex);
    layout.attributeCount = attributes.size();
    layout.attributes = attributes.data();
    if (warped)
    {
        descriptor.vertex.bufferCount = 1;
        descriptor.vertex.buffers = &layout;
    }
    descriptor.fragment = &fragment;
    descriptor.multisample.count = samples;
    auto pipeline = m_context.device().CreateRenderPipeline(&descriptor);
    wgpu::SamplerDescriptor samplerDescriptor;
    samplerDescriptor.minFilter = wgpu::FilterMode::Linear;
    samplerDescriptor.magFilter = wgpu::FilterMode::Linear;
    auto sampler = m_context.device().CreateSampler(&samplerDescriptor);
    if (!m_context.healthy())
    {
        error = "Could not initialize the WebGPU texture blitter.";
        return false;
    }
    m_pipeline = std::move(pipeline);
    m_sampler = std::move(sampler);
    m_bindGroup = nullptr;
    m_source = nullptr;
    m_samples = samples;
    m_format = format;
    return true;
}

bool
TextureBlitter::encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& source,
                       const wgpu::TextureView& destination, std::string& error) const
{
    return encode(encoder, source, destination, {}, error);
}

bool
TextureBlitter::encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& source,
                       const wgpu::TextureView& destination, const DisplayMapping& mapping,
                       std::string& error) const
{
    if (m_samples != 1 || m_indexCount != 0)
    {
        error = "A multisampled or warped WebGPU blit requires a render target.";
        return false;
    }
    return encodeAttachments(encoder, source, destination, nullptr, mapping, 1, error);
}

bool
TextureBlitter::encode(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& source,
                       const RenderTarget& destination, const DisplayMapping& mapping,
                       std::string& error) const
{
    if (destination.samples() != m_samples || destination.format() != m_format)
    {
        error = "The WebGPU blit target does not match the pipeline format or sample count.";
        return false;
    }
    return encodeAttachments(encoder, source, destination.renderColorView(),
                             m_samples > 1 ? destination.colorView() : nullptr, mapping,
                             static_cast<float>(destination.height()) / destination.width(), error);
}

bool
TextureBlitter::encodeRegion(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& source,
                              const RenderTarget& destination, const Region& region, std::string& error) const
{
    if (destination.samples() != m_samples || destination.format() != m_format ||
        region.width == 0 || region.height == 0 ||
        region.x > destination.width() || region.y > destination.height() ||
        region.width > destination.width() - region.x || region.height > destination.height() - region.y)
    {
        error = "Invalid WebGPU presentation region, format, or sample count.";
        return false;
    }
    return encodeAttachments(encoder, source, destination.renderColorView(),
                             m_samples > 1 ? destination.colorView() : nullptr, {},
                             static_cast<float>(region.height) / region.width, error, &region);
}

bool
TextureBlitter::encodeAttachments(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& source,
                                  const wgpu::TextureView& destination, const wgpu::TextureView& resolve,
                                  const DisplayMapping& mapping, float screenRatio, std::string& error,
                                  const Region* region) const
{
    error.clear();
    if (m_pipeline == nullptr || source == nullptr || destination == nullptr || !m_context.healthy() ||
        !std::isfinite(mapping.exposure) || mapping.exposure <= 0 ||
        !std::isfinite(screenRatio) || screenRatio <= 0 ||
        static_cast<unsigned int>(mapping.curve) > static_cast<unsigned int>(DisplayMapping::Curve::Reinhard))
    {
        error = "Cannot blit uninitialized WebGPU textures, pipeline, or unhealthy device.";
        return false;
    }
    Uniforms uniforms{ static_cast<std::uint32_t>(mapping.curve), mapping.exposure, screenRatio,
                       (m_indexCount != 0 ? 1u : 0u) | (mapping.decodeSRGB ? 2u : 0u) };
    if (m_bindGroup == nullptr || m_source.Get() != source.Get() || m_uniforms != uniforms)
    {
        // Keep replaced uniforms immutable for commands awaiting submission.
        auto buffer = uploadBuffer(m_context, std::as_bytes(std::span(&uniforms, 1)),
                                   wgpu::BufferUsage::Uniform, error);
        if (buffer == nullptr)
            return false;
        std::array<wgpu::BindGroupEntry, 3> entries{};
        entries[0].binding = 0;
        entries[0].textureView = source;
        entries[1].binding = 1;
        entries[1].sampler = m_sampler;
        entries[2].binding = 2;
        entries[2].buffer = buffer;
        entries[2].size = sizeof(uniforms);
        wgpu::BindGroupDescriptor descriptor;
        descriptor.layout = m_pipeline.GetBindGroupLayout(0);
        descriptor.entryCount = entries.size();
        descriptor.entries = entries.data();
        auto group = m_context.device().CreateBindGroup(&descriptor);
        if (group == nullptr || !m_context.healthy())
        {
            error = "Could not create the WebGPU texture blit bindings.";
            return false;
        }
        m_bindGroup = std::move(group);
        m_source = source;
        m_uniforms = uniforms;
    }
    wgpu::RenderPassColorAttachment attachment;
    attachment.view = destination;
    attachment.resolveTarget = resolve;
    attachment.loadOp = region == nullptr ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
    attachment.storeOp = wgpu::StoreOp::Store;
    attachment.clearValue = { 0, 0, 0, 1 };
    wgpu::RenderPassDescriptor passDescriptor;
    passDescriptor.label = "Celestia texture blit";
    passDescriptor.colorAttachmentCount = 1;
    passDescriptor.colorAttachments = &attachment;
    auto pass = encoder.BeginRenderPass(&passDescriptor);
    pass.SetPipeline(m_pipeline);
    pass.SetBindGroup(0, m_bindGroup);
    if (region != nullptr)
    {
        pass.SetViewport(region->x, region->y, region->width, region->height, 0, 1);
        pass.SetScissorRect(region->x, region->y, region->width, region->height);
    }
    if (m_indexCount != 0)
    {
        pass.SetVertexBuffer(0, m_vertices);
        pass.SetIndexBuffer(m_indices, wgpu::IndexFormat::Uint32);
        pass.DrawIndexed(m_indexCount);
    }
    else
        pass.Draw(3);
    pass.End();
    if (!m_context.healthy())
    {
        error = "WebGPU reported an error while blitting a texture.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
