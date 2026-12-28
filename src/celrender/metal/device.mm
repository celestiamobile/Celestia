// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <celimage/pixelformat.h>
#include <celrender/offscreenshaders.h>

namespace celestia::metal
{

void Buffer::allocate(std::size_t size)
{
    if (size && storage->handle.length == size && storage.use_count() == 1)
        return;

    // Keep at most two earlier stores for triple buffering. Recorded commands
    // retain each store until completion, even if we evict it here.
    if (storage->handle)
    {
        for (auto& old : previous)
        {
            if (old.use_count() == 1 && old->handle.length == size)
            {
                storage.swap(old);
                return;
            }
        }
        previous[1] = std::move(previous[0]);
        previous[0] = std::move(storage);
    }
    storage = std::make_shared<Storage>();
    if (size && size <= queue.device.maxBufferLength)
        storage->handle = [queue.device newBufferWithLength:size options:MTLResourceStorageModeShared];
}

void Buffer::setData(std::span<const std::byte> data, Usage)
{
    allocate(data.size());
    storage->indexMax.clear();
    if (storage->handle)
        std::memcpy(storage->handle.contents, data.data(), data.size());
}

void Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    auto size = storage->handle.length;
    if (offset > size || data.size() > size - offset || data.empty())
        return;
    // Queued draws must keep their original bytes, but appending is safe.
    if (storage.use_count() > 1 && offset < storage->readEnd)
    {
        auto old = storage;
        allocate(size);
        if (!storage->handle)
            return;
        auto* dst = static_cast<std::byte*>(storage->handle.contents);
        auto* src = static_cast<const std::byte*>(old->handle.contents);
        const auto end = offset + data.size();
        if (offset)
            std::memcpy(dst, src, offset);
        if (end < size)
            std::memcpy(dst + end, src + end, size - end);
    }
    storage->indexMax.clear();
    std::memcpy(static_cast<std::byte*>(storage->handle.contents) + offset, data.data(), data.size());
}

namespace
{
class Device final : public gpu::Device, private gpu::TargetOperations
{
public:
    Device(Queue q, id<MTLLibrary> lib) : queue(q), library(lib) {}

private:
    Queue queue;
    id<MTLLibrary> library;
    MeterState meter;
    id<MTLTexture> dummy;
    id<MTLSamplerState> dummySampler;
    gpu::TargetOperations& targets() override { return *this; }
    bool requiresExplicitPasses() const noexcept override { return true; }
    bool supportsWireframe() const noexcept override { return true; }
    int maxTextureSize() const noexcept override { return 16384; }
    bool requiresUncompressedTextures() const noexcept override { return !supportsBlockAlignedBC(); }
    bool supportsBlockAlignedBC() const noexcept override
    {
        if (@available(macOS 11.0, iOS 16.4, *))
            return queue.device.supportsBCTextureCompression;
        return false;
    }
    unsigned int maxSamples() const noexcept override { return [queue.device supportsTextureSampleCount:4] ? 4 : 1; }
    bool colorBufferHalfFloat() const noexcept override { return true; }
    std::size_t uniformBufferOffsetAlignment() const noexcept override { return UniformAlignment; }
    bool needsRGBAExpansion(engine::PixelFormat format, bool) const override
    {
        using F = engine::PixelFormat;
        return format == F::RGB || format == F::BGR || format == F::sRGB ||
               format == F::Luminance || format == F::sLuminance || format == F::LumAlpha || format == F::sLumAlpha;
    }
    std::unique_ptr<gpu::CommandEncoder> createCommandEncoder(gpu::PipelineStateCache&, bool transparent) override
    {
        return createEncoder(queue, transparent, meter);
    }
    bool submit(std::unique_ptr<gpu::CommandBuffer> commands) override
    {
        auto* native = dynamic_cast<Commands*>(commands.get());
        if (!native || native->handle.commandQueue != queue)
            return false;
        // Keep recorded read ranges live until the GPU has finished with them.
        auto buffers = std::make_shared<Commands::Buffers>(std::move(native->buffers));
        [native->handle addCompletedHandler:^(id<MTLCommandBuffer> cmd) {
            buffers->clear();
            if (cmd.error)
                NSLog(@"Metal command failed: %@", cmd.error);
        }];
        [native->handle commit];
        return true;
    }
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type) override
    {
        return gpu::Buffer::SharedPtr(new Buffer(queue, type), false);
    }
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type, std::size_t size, gpu::Buffer::Usage) override
    {
        auto buffer = createBuffer(type);
        static_cast<Buffer&>(*buffer).allocate(size);
        return buffer;
    }
    gpu::Buffer::SharedPtr createCheckedBuffer(gpu::Buffer::Type type, std::size_t size, gpu::Buffer::Usage usage) override
    {
        auto buffer = createBuffer(type, size, usage);
        if (!static_cast<Buffer&>(*buffer).storage->handle)
            return {};
        return buffer;
    }
    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int width, unsigned int height,
        gpu::Attachment attachments, int samples, bool hdr) override
    {
        using A = gpu::Attachment;
        if (!width || !height || width > unsigned(maxTextureSize()) || height > unsigned(maxTextureSize()) ||
            (samples != 1 && (samples != 4 || maxSamples() < 4 || attachments == A::Depth)) ||
            (attachments != A::Depth && attachments != A::Color && attachments != (A::Color | A::Depth) &&
             attachments != (A::Color | A::Depth | A::Stencil) &&
             !(hdr && supportsMetering() && attachments == (A::Color | A::Depth | A::Stencil | A::Meter))))
            return nullptr;
        auto target = std::make_unique<Target>(queue, width, height, attachments, samples, hdr);
        if (!target->isValid())
            return nullptr;
        target->destination = makeBinding(reinterpret_cast<std::uintptr_t>(target.get()));
        return target;
    }
    std::unique_ptr<gpu::SamplerState> createSampler(const gpu::Sampler& desc) override
    {
        using S = gpu::Sampler;
        auto address = [](S::AddressMode mode)
        {
            switch (mode)
            {
            case S::AddressMode::Wrap: return MTLSamplerAddressModeRepeat;
            case S::AddressMode::Mirror: return MTLSamplerAddressModeMirrorRepeat;
            case S::AddressMode::BorderClamp: return MTLSamplerAddressModeClampToZero;
            default: return MTLSamplerAddressModeClampToEdge;
            }
        };
        auto* info = [MTLSamplerDescriptor new];
        info.sAddressMode = address(desc.wrapS);
        info.rAddressMode = info.sAddressMode;
        info.tAddressMode = address(desc.wrapT);
        info.minFilter = desc.minFilter == S::Filter::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        info.magFilter = desc.magFilter == S::Filter::Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        if (desc.mipFilter != S::MipFilter::None)
            info.mipFilter = desc.mipFilter == S::MipFilter::Linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        info.maxAnisotropy = std::clamp(desc.anisotropy, 1, 16);
        auto sampler = std::make_unique<Sampler>();
        sampler->queue = queue;
        sampler->handle = [queue.device newSamplerStateWithDescriptor:info];
        return sampler->handle ? std::move(sampler) : nullptr;
    }
    std::unique_ptr<gpu::SampledTexture> createSampledTexture(gpu::SampledTexture::Type type, const gpu::Sampler&) override
    {
        return type == gpu::SampledTexture::Type::Cube ? nullptr : std::make_unique<Texture>(queue, type);
    }
    std::unique_ptr<ShaderSourceProvider> createShaderSourceProvider() override
    {
        return std::make_unique<gpu::OffscreenShaderSources>([](const std::string& name) { return name; });
    }
    std::unique_ptr<gpu::ShaderProgram> createShaderProgram(const gpu::ShaderProgram::Sources& src,
                                                          gpu::ShaderProgram::Features features) override
    {
        auto depth = src.depthTexture.slot;
        auto data = src.dataTexture.slot;
        if (src.vertex.empty() || src.fragment.empty() || features.preferTextureGather ||
            !src.attributes.empty() || !src.outputs.empty() || src.uniformBlocks.size() > 1 ||
            (!src.specialization.empty() && src.specialization.size() != 16) ||
            (depth.specified() && depth.index() >= 32) || (data.specified() && data.index() >= 32) ||
            (src.compareDepth && (!depth.specified() || features.multisampleDepth || samplerIndex(depth.index() + 1) >= 16)))
            return nullptr;
        unsigned int textures = depth.specified() ? 1u << depth.index() : 0;
        unsigned int samplers = src.compareDepth ? 1u << samplerIndex(depth.index() + 1) : 0;
        if (src.fallbackData || data.specified())
        {
            const auto bit = 1u << (src.fallbackData ? 15 : data.index());
            if (textures & bit)
                return nullptr;
            textures |= bit;
        }
        for (auto pairs : { src.textureSamplers, src.fallbackSamplers })
        {
            for (const auto& pair : pairs)
            {
                const auto slot = pair.texture.index();
                const auto sampler = samplerIndex(pair.sampler);
                if (slot >= 32 || sampler >= 16 || (textures & (1u << slot)) || (samplers & (1u << sampler)))
                    return nullptr;
                textures |= 1u << slot;
                samplers |= 1u << sampler;
            }
        }
        auto program = std::make_unique<Program>();
        program->queue = queue;
        program->vertex = [library newFunctionWithName:@((std::string(src.vertex) + "_vs").c_str())];
        program->fragment = [library newFunctionWithName:@((std::string(src.fragment) + "_fs").c_str())];
        if (!program->vertex || !program->fragment)
            return nullptr;
        program->pairs.assign(src.textureSamplers.begin(), src.textureSamplers.end());
        program->depth = depth;
        program->multisampleDepth = features.multisampleDepth;
        program->sceneLight = src.sceneLight;
        program->specialization.assign(src.specialization.begin(), src.specialization.end());
        if (src.compareDepth)
        {
            auto* info = [MTLSamplerDescriptor new];
            info.compareFunction = MTLCompareFunctionLessEqual;
            info.minFilter = info.magFilter = MTLSamplerMinMagFilterLinear;
            program->comparison = [queue.device newSamplerStateWithDescriptor:info];
            if (!program->comparison)
                return nullptr;
        }
        if (!src.fallbackData)
            program->data = data;
        if (src.fallbackData || !src.fallbackSamplers.empty())
        {
            if (!dummy)
            {
                auto* info = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                               width:1 height:1 mipmapped:NO];
                info.usage = MTLTextureUsageShaderRead;
                dummy = [queue.device newTextureWithDescriptor:info];
                const std::uint32_t zero = 0;
                [dummy replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&zero bytesPerRow:4];
            }
            if (!dummySampler)
                dummySampler = [queue.device newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
            if (!dummy || !dummySampler)
                return nullptr;
            program->dummy = dummy;
            program->dummySampler = dummySampler;
            program->fallbackData = src.fallbackData;
            program->fallbacks.assign(src.fallbackSamplers.begin(), src.fallbackSamplers.end());
        }
        if (!src.uniformBlocks.empty())
        {
            const auto& block = src.uniformBlocks.front();
            if ((block.slot >= FirstVertexBuffer && block.slot != 16) || !block.size ||
                (block.slot == ScaleIndex && src.sceneLight) ||
                (block.slot == SpecializationIndex && !src.specialization.empty()))
                return nullptr;
            program->uniform = block.slot;
            program->uniformSize = block.size;
        }
        return program;
    }
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor& desc) override
    {
        auto* shader = dynamic_cast<const Program*>(&desc.program);
        using C = gpu::RenderTarget::ColorFormat;
        using D = gpu::RenderTarget::DepthFormat;
        const bool metered = desc.target.meter != C::None;
        if (!shader || shader->queue != queue ||
            (desc.target.samples != 1 && (desc.target.samples != 4 || maxSamples() < 4)) ||
            (metered && (!supportsMetering() || desc.target.color == C::None)) ||
            (!metered && desc.target.maskMeter) ||
            (desc.target.depth == D::None && (desc.target.color == C::None || desc.state.depthTest || desc.state.depthMask)) ||
            (desc.stencil != gpu::StencilMode::Disabled && desc.target.depth != D::Depth24Stencil8))
            return nullptr;
        auto pipeline = std::make_unique<Pipeline>(desc, *shader);
        if (metered && pipeline->handle && !pipeline->metered)
        {
            meter.failed = true;
            return nullptr;
        }
        return pipeline->handle && pipeline->depth ? std::move(pipeline) : nullptr;
    }
    gpu::RenderTarget* renderTarget(std::uintptr_t value) const override { return reinterpret_cast<Target*>(value); }
    bool bind(std::uintptr_t, bool) override { return false; }
    bool beginPass(std::uintptr_t, const gpu::PassLoad&) override { return false; }
    bool supportsMetering() const override { return !meter.failed; }
    void setMetering(bool) override {}
    void setMeterWrites(bool enabled) override { meter.writes = enabled; }
    void setViewport(int, int, int, int) override {}
    std::array<float, 2> depthRange() const override { return { 0, 1 }; }
    void setDepthRange(float, float) override {}
    void clearAttachments(gpu::Attachment, const std::array<float, 4>&) override {}
    void setVertexConstant(unsigned int, float, float, float, float) override {}
    void setVertexConstant(unsigned int, const Color&) override {}
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format format, int w, int h, gpu::Sampler sampler,
                                                       std::span<const gpu::DataTexture::Region> initial) override
    {
        using F = gpu::DataTexture::Format;
        if (w <= 0 || h <= 0 || w > maxTextureSize() || h > maxTextureSize())
            return nullptr;
        MTLPixelFormat pixelFormat;
        switch (format)
        {
        case F::R8: pixelFormat = MTLPixelFormatR8Unorm; break;
        case F::RG8: pixelFormat = MTLPixelFormatRG8Unorm; break;
        case F::RGBA16F: pixelFormat = MTLPixelFormatRGBA16Float; break;
        case F::RGBA32F: pixelFormat = MTLPixelFormatRGBA32Float; break;
        default: return nullptr;
        }
        auto texture = std::make_unique<DataTexture>();
        texture->queue = queue;
        if (format != F::RGBA32F)
        {
            texture->sampler = createSampler(sampler);
            if (!texture->sampler)
                return nullptr;
        }
        auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pixelFormat width:w height:h mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModePrivate;
        texture->image = [queue.device newTextureWithDescriptor:desc];
        if (!texture->image)
            return nullptr;
        for (const auto& region : initial)
            texture->update(region);
        return texture;
    }
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override { return metal::createPixelReadback(queue); }
    bool readRGBA8(const gpu::RenderTarget& target, int x, int y, int w, int h, std::byte* pixels) override
    {
        auto* t = dynamic_cast<const Target*>(&target);
        return t && t->queue == queue && readRegion(*t, x, y, w, h, pixels);
    }
};
} // namespace

std::unique_ptr<gpu::Device> createDevice()
{
    auto device = MTLCreateSystemDefaultDevice();
    auto queue = [device newCommandQueue];
    if (!queue)
        return nullptr;
    NSError* error = nil;
    auto library = [device newLibraryWithURL:[NSURL fileURLWithPath:@"shaders/celestia.metallib"] error:&error];
    if (!library)
    {
        NSLog(@"Cannot load Celestia Metal shaders: %@", error);
        return nullptr;
    }
    return std::make_unique<Device>(queue, library);
}

} // namespace celestia::metal
