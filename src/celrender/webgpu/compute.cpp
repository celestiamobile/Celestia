// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::webgpu
{
namespace
{
using Access = gpu::ComputeBufferBinding::Access;

class Compute final : public gpu::ComputePipeline
{
public:
    Compute(const wgpu::Device& device, const wgpu::Limits& limits, const gpu::ComputePipelineDescriptor& desc,
            gpu::TargetOperations& operations) :
        ComputePipeline(desc), owner(device), targets(operations)
    {
        maxGroups.fill(limits.maxComputeWorkgroupsPerDimension);
        uniformAlignment = limits.minUniformBufferOffsetAlignment;
        storageAlignment = limits.minStorageBufferOffsetAlignment;
        maxUniformSize = limits.maxUniformBufferBindingSize;
        maxStorageSize = limits.maxStorageBufferBindingSize;
    }

    bool init(const wgpu::Instance& instance, std::string_view source)
    {
        std::vector<wgpu::BindGroupLayoutEntry> entries;
        auto add = [&](unsigned int slot) -> wgpu::BindGroupLayoutEntry&
        {
            auto& entry = entries.emplace_back();
            entry.binding = slot;
            entry.visibility = wgpu::ShaderStage::Compute;
            return entry;
        };
        for (const auto& binding : buffers)
        {
            if (binding.minSize > (binding.access == Access::Uniform ? maxUniformSize : maxStorageSize))
                return false;
            auto& buffer = add(binding.slot).buffer;
            buffer.minBindingSize = binding.minSize;
            switch (binding.access)
            {
            case Access::Uniform:   buffer.type = wgpu::BufferBindingType::Uniform; break;
            case Access::ReadOnly:  buffer.type = wgpu::BufferBindingType::ReadOnlyStorage; break;
            case Access::ReadWrite: buffer.type = wgpu::BufferBindingType::Storage; break;
            }
        }
        for (const auto& input : textures)
        {
            auto& texture = add(input.texture).texture;
            texture.sampleType = wgpu::TextureSampleType::Float;
            texture.viewDimension = wgpu::TextureViewDimension::e2D;
            add(input.sampler).sampler.type = wgpu::SamplerBindingType::Filtering;
        }
        if (output.specified())
        {
            auto& image = add(output.index()).storageTexture;
            image.access = wgpu::StorageTextureAccess::WriteOnly;
            image.format = wgpu::TextureFormat::RGBA16Float;
            image.viewDimension = wgpu::TextureViewDimension::e2D;
        }

        owner.PushErrorScope(wgpu::ErrorFilter::Validation);
        wgpu::BindGroupLayoutDescriptor group;
        group.entryCount = entries.size();
        group.entries = entries.data();
        bindings = owner.CreateBindGroupLayout(&group);
        wgpu::PipelineLayoutDescriptor layout;
        layout.bindGroupLayoutCount = 1;
        layout.bindGroupLayouts = &bindings;
        wgpu::ShaderSourceWGSL wgsl;
        wgsl.code = source;
        wgpu::ShaderModuleDescriptor module;
        module.nextInChain = &wgsl;
        wgpu::ComputePipelineDescriptor desc;
        desc.layout = owner.CreatePipelineLayout(&layout);
        desc.compute.module = owner.CreateShaderModule(&module);
        desc.compute.entryPoint = "main";
        pipeline = owner.CreateComputePipeline(&desc);
        return endErrorScope(instance, owner) && pipeline;
    }

    bool dispatch(const wgpu::CommandEncoder& encoder, Commands& commands, const gpu::ComputeDispatch& work) const
    {
        if (!accepts(work))
            return false;
        std::vector<wgpu::BindGroupEntry> entries;
        entries.reserve(buffers.size() + textures.size() * 2 + output.specified());
        for (std::size_t i = 0; i < buffers.size(); ++i)
        {
            const auto& range = work.buffers[i];
            auto* buffer = dynamic_cast<const Buffer*>(&range.buffer);
            if (!buffer || !buffer->handle || buffer->owner.Get() != owner.Get() ||
                (buffers[i].access != Access::Uniform && !buffer->storage) ||
                range.offset > buffer->size || range.size > buffer->size - range.offset)
                return false;
            auto& entry = entries.emplace_back();
            entry.binding = buffers[i].slot;
            entry.buffer = buffer->handle;
            entry.offset = range.offset;
            entry.size = range.size;
        }
        for (std::size_t i = 0; i < textures.size(); ++i)
        {
            const auto& input = work.textures[i];
            auto* data = dynamic_cast<const DataTexture*>(input.data);
            auto* sampler = dynamic_cast<const Sampler*>(data ? data->sampler.get() : input.sampler);
            if (!sampler || !sampler->handle || sampler->owner.Get() != owner.Get())
                return false;
            auto& view = entries.emplace_back();
            view.binding = textures[i].texture;
            if (input.meter)
            {
                auto* scene = dynamic_cast<const Target*>(input.meter);
                if (!scene || !scene->binding().belongsTo(targets))
                    return false;
                view.textureView = scene->meter;
            }
            else
            {
                auto* texture = dynamic_cast<const SampledTexture*>(input.texture);
                if (data ? data->owner.Get() != owner.Get() : !texture || texture->owner.Get() != owner.Get())
                    return false;
                view.textureView = data ? data->view : texture->view;
            }
            auto& state = entries.emplace_back();
            state.binding = textures[i].sampler;
            state.sampler = sampler->handle;
        }
        if (work.output)
        {
            auto* image = dynamic_cast<const DataTexture*>(work.output);
            if (!image || image->owner.Get() != owner.Get() ||
                !(image->texture.GetUsage() & wgpu::TextureUsage::StorageBinding))
                return false;
            auto& entry = entries.emplace_back();
            entry.binding = output.index();
            entry.textureView = image->view;
        }

        wgpu::BindGroupDescriptor group;
        group.layout = bindings;
        group.entryCount = entries.size();
        group.entries = entries.data();
        auto resources = owner.CreateBindGroup(&group);
        if (!resources)
            return false;

        // Uniform uploads may be interleaved with encoding, just as for draws.
        for (const auto& range : work.buffers)
            if (range.buffer.type() == gpu::Buffer::Type::Uniform)
                commands.recordRead(static_cast<const Buffer&>(range.buffer), range.offset, range.offset + range.size);
        auto pass = encoder.BeginComputePass();
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, resources);
        pass.DispatchWorkgroups(work.groups[0], work.groups[1], work.groups[2]);
        pass.End();
        return true;
    }

    wgpu::Device owner;
    gpu::TargetOperations& targets;
    wgpu::BindGroupLayout bindings;
    wgpu::ComputePipeline pipeline;
};
} // namespace

std::unique_ptr<gpu::ComputePipeline> createComputePipeline(const wgpu::Instance& instance, const wgpu::Device& device,
                                                          const wgpu::Limits& limits, const gpu::ComputePipelineDescriptor& desc,
                                                          gpu::TargetOperations& targets)
{
    auto pipeline = std::make_unique<Compute>(device, limits, desc, targets);
    if (!pipeline->init(instance, desc.source))
        return nullptr;
    return pipeline;
}

bool dispatchCompute(const wgpu::Device& device, const wgpu::CommandEncoder& encoder, Commands& commands,
                     const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work)
{
    auto* native = dynamic_cast<const Compute*>(&pipeline);
    return native && native->owner.Get() == device.Get() && native->dispatch(encoder, commands, work);
}

} // namespace celestia::webgpu
