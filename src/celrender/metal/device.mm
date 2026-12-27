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
    gpu::TargetOperations& targets() override { return *this; }
    bool requiresExplicitPasses() const noexcept override { return true; }
    int maxTextureSize() const noexcept override { return 16384; }
    bool requiresUncompressedTextures() const noexcept override { return true; }
    unsigned int maxSamples() const noexcept override { return 1; }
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
        return createEncoder(queue, transparent);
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
    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int width, unsigned int height,
        gpu::Attachment attachments, int samples, bool hdr) override
    {
        using A = gpu::Attachment;
        if (!width || !height || width > unsigned(maxTextureSize()) || height > unsigned(maxTextureSize()) ||
            samples != 1 || (attachments != A::Color && attachments != (A::Color | A::Depth) &&
                             attachments != (A::Color | A::Depth | A::Stencil)))
            return nullptr;
        auto target = std::make_unique<Target>(queue, width, height, attachments, hdr);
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
        if (src.vertex.empty() || src.fragment.empty() || features.multisampleDepth || features.preferTextureGather ||
            src.uniformBlocks.size() > 1 || src.textureSamplers.size() > 3 ||
            (src.depthTexture.slot.specified() && src.depthTexture.slot.index() >= 16))
            return nullptr;
        for (const auto& pair : src.textureSamplers)
            if (pair.texture.index() >= 16 || pair.sampler >= 16)
                return nullptr;
        auto program = std::make_unique<Program>();
        program->queue = queue;
        program->vertex = [library newFunctionWithName:@((std::string(src.vertex) + "_vs").c_str())];
        program->fragment = [library newFunctionWithName:@((std::string(src.fragment) + "_fs").c_str())];
        if (!program->vertex || !program->fragment)
            return nullptr;
        program->pairs.assign(src.textureSamplers.begin(), src.textureSamplers.end());
        program->depth = src.depthTexture.slot;
        if (!src.uniformBlocks.empty())
        {
            const auto& block = src.uniformBlocks.front();
            if (block.slot >= FirstVertexBuffer || !block.size)
                return nullptr;
            program->uniform = block.slot;
            program->uniformSize = block.size;
        }
        return program;
    }
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor& desc) override
    {
        auto* shader = dynamic_cast<const Program*>(&desc.program);
        if (!shader || shader->queue != queue || desc.target.samples != 1 ||
            desc.target.meter != gpu::RenderTarget::ColorFormat::None || desc.target.color == gpu::RenderTarget::ColorFormat::None)
            return nullptr;
        auto pipeline = std::make_unique<Pipeline>(desc, *shader);
        return pipeline->handle && pipeline->depth ? std::move(pipeline) : nullptr;
    }
    gpu::RenderTarget* renderTarget(std::uintptr_t value) const override { return reinterpret_cast<Target*>(value); }
    bool bind(std::uintptr_t, bool) override { return false; }
    bool beginPass(std::uintptr_t, const gpu::PassLoad&) override { return false; }
    void setMetering(bool) override {}
    void setViewport(int, int, int, int) override {}
    std::array<float, 2> depthRange() const override { return { 0, 1 }; }
    void setDepthRange(float, float) override {}
    void clearAttachments(gpu::Attachment, const std::array<float, 4>&) override {}
    void setVertexConstant(unsigned int, float, float, float, float) override {}
    void setVertexConstant(unsigned int, const Color&) override {}
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format, int, int, gpu::Sampler,
                                                       std::span<const gpu::DataTexture::Region>) override { return nullptr; }
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override { return nullptr; }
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
