// SPDX-License-Identifier: GPL-2.0-or-later

#include "blit.h"
#include "resources.h"

namespace celestia::webgpu
{

TextureBlitter::TextureBlitter(const Context& context) :
    m_instance(context.instance), m_device(context.device)
{
    wgpu::ShaderSourceWGSL source;
    source.code = R"(
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var linearSampler: sampler;
@group(0) @binding(2) var depth: texture_depth_2d;
@group(0) @binding(3) var msDepth: texture_depth_multisampled_2d;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex fn vs(@builtin(vertex_index) index: u32) -> Vertex {
    let uv = array(vec2f(0, 0), vec2f(2, 0), vec2f(0, 2))[index];
    return Vertex(vec4f(uv * vec2f(2, -2) + vec2f(-1, 1), 0, 1), uv);
}

@fragment fn fs(input: Vertex) -> @location(0) vec4f {
    return textureSampleLevel(image, linearSampler, input.uv, 0.0);
}

@fragment fn decodeSRGB(input: Vertex) -> @location(0) vec4f {
    let c = textureSampleLevel(image, linearSampler, input.uv, 0.0);
    let rgb = select(pow((c.rgb + 0.055) / 1.055, vec3f(2.4)), c.rgb / 12.92, c.rgb <= vec3f(0.04045));
    return vec4f(rgb, c.a);
}

@fragment fn copyDepth(input: Vertex) -> @builtin(frag_depth) f32 {
    return textureLoad(depth, vec2i(input.position.xy), 0);
}

@fragment fn copyMSDepth(input: Vertex) -> @builtin(frag_depth) f32 {
    return textureLoad(msDepth, vec2i(input.position.xy), 0);
}
)";
    wgpu::ShaderModuleDescriptor module;
    module.nextInChain = &source;
    m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
    m_shader = m_device.CreateShaderModule(&module);
    if (!endErrorScope(m_instance, m_device))
        m_shader = nullptr;

    wgpu::SamplerDescriptor sampler;
    sampler.minFilter = sampler.magFilter = wgpu::FilterMode::Linear;
    m_sampler = m_device.CreateSampler(&sampler);
}

wgpu::RenderPipeline TextureBlitter::createPipeline(wgpu::TextureFormat format, Mode mode)
{
    wgpu::ColorTargetState target;
    wgpu::DepthStencilState depth;
    wgpu::FragmentState fragment;
    fragment.module = m_shader;
    wgpu::RenderPipelineDescriptor desc;
    desc.vertex.module = m_shader;
    desc.fragment = &fragment;
    if (mode == Mode::Depth || mode == Mode::MultisampleDepth)
    {
        fragment.entryPoint = mode == Mode::Depth ? "copyDepth" : "copyMSDepth";
        depth.format = format;
        depth.depthCompare = wgpu::CompareFunction::Always;
        depth.depthWriteEnabled = true;
        desc.depthStencil = &depth;
    }
    else
    {
        fragment.entryPoint = mode == Mode::DecodeSRGB ? "decodeSRGB" : "fs";
        target.format = format;
        fragment.targetCount = 1;
        fragment.targets = &target;
    }
    m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
    auto pipeline = m_device.CreateRenderPipeline(&desc);
    if (!endErrorScope(m_instance, m_device))
        return nullptr;
    return pipeline;
}

bool TextureBlitter::blit(const wgpu::Texture& source, const wgpu::Texture& destination, bool preserveEncodedRGB)
{
    if (!source || !destination || !m_sampler || source.GetSampleCount() != 1)
        return false;
    using Format = wgpu::TextureFormat;
    const auto input = source.GetFormat();
    if (input != Format::RGBA8Unorm && input != Format::BGRA8Unorm && input != Format::RGBA16Float &&
        input != Format::RGBA8UnormSrgb && input != Format::BGRA8UnormSrgb)
        return false;
    const auto format = destination.GetFormat();
    const auto srgb = [](Format f) { return f == Format::RGBA8UnormSrgb || f == Format::BGRA8UnormSrgb; };
    const bool decode = preserveEncodedRGB && srgb(format) && !srgb(input);
    return submit(source, destination, decode ? Mode::DecodeSRGB : Mode::Color);
}

bool TextureBlitter::blitDepth(const wgpu::Texture& source, const wgpu::Texture& destination)
{
    if (!source || !destination || destination.GetFormat() != wgpu::TextureFormat::Depth32Float ||
        source.GetWidth() != destination.GetWidth() || source.GetHeight() != destination.GetHeight() ||
        (source.GetSampleCount() != 1 && source.GetSampleCount() != 4))
        return false;
    switch (source.GetFormat())
    {
    case wgpu::TextureFormat::Depth24Plus:
    case wgpu::TextureFormat::Depth24PlusStencil8:
    case wgpu::TextureFormat::Depth32Float:
    case wgpu::TextureFormat::Depth32FloatStencil8:
        return submit(source, destination, source.GetSampleCount() == 1 ? Mode::Depth : Mode::MultisampleDepth);
    default:
        return false;
    }
}

bool TextureBlitter::submit(const wgpu::Texture& source, const wgpu::Texture& destination, Mode mode)
{
    if (!m_shader || source.Get() == destination.Get() ||
        !(source.GetUsage() & wgpu::TextureUsage::TextureBinding) ||
        !(destination.GetUsage() & wgpu::TextureUsage::RenderAttachment) ||
        destination.GetSampleCount() != 1 ||
        source.GetDimension() != wgpu::TextureDimension::e2D || destination.GetDimension() != wgpu::TextureDimension::e2D ||
        source.GetDepthOrArrayLayers() != 1 || destination.GetDepthOrArrayLayers() != 1)
        return false;

    const auto format = destination.GetFormat();
    auto [it, inserted] = m_pipelines.try_emplace(std::pair{ format, mode });
    if (inserted)
        it->second = createPipeline(format, mode);
    const auto& pipeline = it->second;
    if (!pipeline)
        return false;

    m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
    wgpu::TextureViewDescriptor view;
    view.mipLevelCount = 1;
    wgpu::BindGroupEntry entries[2];
    wgpu::BindGroupDescriptor group;
    group.layout = pipeline.GetBindGroupLayout(0);
    group.entries = entries;

    wgpu::RenderPassColorAttachment color;
    wgpu::RenderPassDepthStencilAttachment depth;
    wgpu::RenderPassDescriptor desc;
    if (mode == Mode::Depth || mode == Mode::MultisampleDepth)
    {
        depth.view = destination.CreateView(&view);
        depth.depthLoadOp = wgpu::LoadOp::Clear;
        depth.depthClearValue = 1.f;
        depth.depthStoreOp = wgpu::StoreOp::Store;
        desc.depthStencilAttachment = &depth;
        view.aspect = wgpu::TextureAspect::DepthOnly;
        entries[0].binding = mode == Mode::Depth ? 2 : 3;
        group.entryCount = 1;
    }
    else
    {
        color.view = destination.CreateView(&view);
        color.loadOp = wgpu::LoadOp::Clear;
        color.storeOp = wgpu::StoreOp::Store;
        desc.colorAttachmentCount = 1;
        desc.colorAttachments = &color;
        entries[0].binding = 0;
        entries[1].binding = 1;
        entries[1].sampler = m_sampler;
        group.entryCount = 2;
    }
    entries[0].textureView = source.CreateView(&view);
    auto encoder = m_device.CreateCommandEncoder();
    auto pass = encoder.BeginRenderPass(&desc);
    pass.SetPipeline(pipeline);
    pass.SetBindGroup(0, m_device.CreateBindGroup(&group));
    pass.Draw(3);
    pass.End();
    auto commands = encoder.Finish();
    m_device.GetQueue().Submit(1, &commands);
    // Dawn can report a clean validation scope when the device was lost.
    return endErrorScope(m_instance, m_device) &&
           m_instance.WaitAny(m_device.GetLostFuture(), 0) == wgpu::WaitStatus::TimedOut;
}

} // namespace celestia::webgpu
