// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "buffer.h"
#include "rendertarget.h"
#include "sampledtexture.h"

namespace celestia::gpu
{

struct ComputeBufferBinding
{
    enum class Access { Uniform, ReadOnly, ReadWrite };
    unsigned int slot;
    Access access;
    std::size_t minSize;
};

struct ComputeTextureBinding
{
    unsigned int texture;
    unsigned int sampler;
};

// GLSL body with layout(binding=...) or WGSL with @group(0), entry point main.
// Bindings must match the shader, including access, type and minimum block size.
// GL uses the texture slot for the combined sampler. Output is a write-only rgba16f image.
struct ComputePipelineDescriptor
{
    std::string_view source;
    std::span<const ComputeBufferBinding> buffers{};
    std::span<const ComputeTextureBinding> textures{};
    TextureSlot output{};

    bool valid() const
    {
        std::vector<unsigned int> bindingSlots;
        for (const auto& binding : buffers)
        {
            if (!binding.minSize || binding.minSize % 4)
                return false;
            bindingSlots.push_back(binding.slot);
        }
        for (const auto& input : textures)
        {
            bindingSlots.push_back(input.texture);
            bindingSlots.push_back(input.sampler);
        }
        if (output.specified())
            bindingSlots.push_back(output.index());
        std::sort(bindingSlots.begin(), bindingSlots.end());
        return !source.empty() && !bindingSlots.empty() && bindingSlots.back() != ~0u &&
               std::adjacent_find(bindingSlots.begin(), bindingSlots.end()) == bindingSlots.end();
    }
};

struct ComputeBuffer
{
    const Buffer& buffer;
    std::size_t offset;
    std::size_t size;
};

struct ComputeTexture
{
    ComputeTexture(const SampledTexture& image, const SamplerState& state) : texture(&image), sampler(&state) {}
    ComputeTexture(const DataTexture& image) : data(&image) {}
    // Sample the resolved physical-light attachment, not the display color.
    ComputeTexture(const RenderTarget& scene, const SamplerState& state) : sampler(&state), meter(&scene) {}

    const SampledTexture* texture{};
    const SamplerState* sampler{};
    const DataTexture* data{};
    const RenderTarget* meter{};
};

// Resources follow descriptor order. Counts are workgroups, not invocations.
// Submit before CPU updates to any referenced storage buffer or texture. Queue
// uploads are not encoder commands. GPU consumers can use the results immediately
// in subsequent passes of the same encoder.
struct ComputeDispatch
{
    std::array<unsigned int, 3> groups;
    std::span<const ComputeBuffer> buffers{};
    std::span<const ComputeTexture> textures{};
    DataTexture* output{};
};

class ComputePipeline : private util::NoMove
{
public:
    virtual ~ComputePipeline() = default;

protected:
    explicit ComputePipeline(const ComputePipelineDescriptor& desc) :
        buffers(desc.buffers.begin(), desc.buffers.end()),
        textures(desc.textures.begin(), desc.textures.end()),
        output(desc.output) {}

    bool accepts(const ComputeDispatch& dispatch) const
    {
        if (buffers.size() != dispatch.buffers.size() || textures.size() != dispatch.textures.size() ||
            output.specified() != (dispatch.output != nullptr))
            return false;
        for (std::size_t i = 0; i < 3; ++i)
            if (!dispatch.groups[i] || dispatch.groups[i] > maxGroups[i])
                return false;
        for (std::size_t i = 0; i < buffers.size(); ++i)
        {
            const auto& range = dispatch.buffers[i];
            const bool uniform = buffers[i].access == ComputeBufferBinding::Access::Uniform;
            const auto alignment = uniform ? uniformAlignment : storageAlignment;
            if (!alignment || range.offset % alignment || range.size % 4 || range.size < buffers[i].minSize ||
                range.size > (uniform ? maxUniformSize : maxStorageSize) ||
                range.buffer.type() != (uniform ? Buffer::Type::Uniform : Buffer::Type::Vertex))
                return false;
            for (std::size_t j = 0; j < i; ++j)
                if (&range.buffer == &dispatch.buffers[j].buffer &&
                    (buffers[i].access == ComputeBufferBinding::Access::ReadWrite ||
                     buffers[j].access == ComputeBufferBinding::Access::ReadWrite))
                    return false;
        }
        for (const auto& input : dispatch.textures)
        {
            if (input.data)
            {
                if (input.data == dispatch.output || input.texture || input.sampler || input.meter)
                    return false;
                continue;
            }
            if (!input.sampler || !input.sampler->isValid())
                return false;
            if (input.meter)
            {
                if (input.texture || !input.meter->hasMeter())
                    return false;
            }
            else if (!input.texture || input.texture->type() != SampledTexture::Type::Image2D ||
                     !input.texture->isSampleable())
            {
                return false;
            }
        }
        return true;
    }

    std::vector<ComputeBufferBinding> buffers;
    std::vector<ComputeTextureBinding> textures;
    TextureSlot output;
    std::array<unsigned int, 3> maxGroups{};
    std::size_t uniformAlignment{}, storageAlignment{};
    std::size_t maxUniformSize{}, maxStorageSize{};
};

} // namespace celestia::gpu
