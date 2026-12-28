// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <iostream>

#include <celengine/shadersource.h>
#include <celimage/pixelformat.h>

namespace celestia::vulkan
{

Context::Context()
{
    vk::ApplicationInfo app("Celestia", 0, nullptr, 0, VK_API_VERSION_1_3);
    vk::InstanceCreateInfo instanceInfo({}, &app);
    constexpr const char* enumeration = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    for (const auto& extension : vk::enumerateInstanceExtensionProperties())
    {
        if (std::strcmp(extension.extensionName, enumeration) == 0)
        {
            instanceInfo.flags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
            instanceInfo.setPEnabledExtensionNames(enumeration);
        }
    }
    instance = vk::createInstanceUnique(instanceInfo);
    for (auto adapter : instance->enumeratePhysicalDevices())
    {
        const auto props = adapter.getProperties();
        if (props.apiVersion < VK_API_VERSION_1_3)
            continue;
        auto features = adapter.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceDynamicRenderingFeatures>();
        auto& rendering = features.get<vk::PhysicalDeviceDynamicRenderingFeatures>();
        if (!rendering.dynamicRendering)
            continue;
        const auto supportedDepth = [&](vk::Format format)
        {
            constexpr auto required = vk::FormatFeatureFlagBits::eDepthStencilAttachment | vk::FormatFeatureFlagBits::eSampledImage;
            return (adapter.getFormatProperties(format).optimalTilingFeatures & required) == required;
        };
        depthStencilFormat = supportedDepth(vk::Format::eD24UnormS8Uint) ? vk::Format::eD24UnormS8Uint
                                                                         : vk::Format::eD32SfloatS8Uint;
        if (!supportedDepth(depthStencilFormat) || !supportedDepth(vk::Format::eD32Sfloat))
            continue;
        auto families = adapter.getQueueFamilyProperties();
        for (unsigned int i = 0; i < families.size(); ++i)
        {
            if (!(families[i].queueFlags & vk::QueueFlagBits::eGraphics))
                continue;
            physical = adapter;
            limits = props.limits;
            const float priority = 1.0f;
            vk::DeviceQueueCreateInfo queueInfo({}, i, 1, &priority);
            vk::DeviceCreateInfo info({}, queueInfo);
            // The portability subset is mandatory on devices that advertise it.
            constexpr const char* subset = "VK_KHR_portability_subset";
            for (const auto& extension : adapter.enumerateDeviceExtensionProperties())
                if (std::strcmp(extension.extensionName, subset) == 0)
                    info.setPEnabledExtensionNames(subset);
            vk::PhysicalDeviceFeatures enabled;
            const auto& supported = features.get<vk::PhysicalDeviceFeatures2>().features;
            enabled.samplerAnisotropy = supported.samplerAnisotropy;
            enabled.textureCompressionBC = supported.textureCompressionBC;
            compressionBC = enabled.textureCompressionBC;
            enabled.robustBufferAccess = supported.robustBufferAccess;
            enabled.independentBlend = supported.independentBlend;
            independentBlend = enabled.independentBlend;
            anisotropy = enabled.samplerAnisotropy;
            info.pEnabledFeatures = &enabled;
            info.pNext = &rendering;
            device = adapter.createDeviceUnique(info);
            queue = device->getQueue(i, 0);
            pool = device->createCommandPoolUnique({ vk::CommandPoolCreateFlagBits::eTransient, i });
            // Android's loader may predate the driver.
            beginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(device->getProcAddr("vkCmdBeginRendering"));
            endRendering = reinterpret_cast<PFN_vkCmdEndRendering>(device->getProcAddr("vkCmdEndRendering"));
            if (!beginRendering || !endRendering)
                throw std::runtime_error("Dynamic rendering unavailable");
            auto supportsFour = [&](vk::Format format, vk::ImageUsageFlags usage)
            {
                vk::ImageFormatProperties properties;
                return physical.getImageFormatProperties(format, vk::ImageType::e2D, vk::ImageTiling::eOptimal,
                                                         usage, {}, &properties) == vk::Result::eSuccess &&
                       (properties.sampleCounts & vk::SampleCountFlagBits::e4);
            };
            using U = vk::ImageUsageFlagBits;
            multisample = supportsFour(vk::Format::eR8G8B8A8Unorm, U::eColorAttachment) &&
                          supportsFour(vk::Format::eR16G16B16A16Sfloat, U::eColorAttachment) &&
                          supportsFour(depthStencilFormat, U::eDepthStencilAttachment | U::eSampled) &&
                          supportsFour(vk::Format::eD32Sfloat, U::eDepthStencilAttachment | U::eSampled);
            vk::SamplerCreateInfo sampler;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
            dummySampler = std::make_shared<vk::UniqueSampler>(device->createSamplerUnique(sampler));
            sampler.minFilter = sampler.magFilter = vk::Filter::eLinear;
            sampler.compareEnable = true;
            sampler.compareOp = vk::CompareOp::eLessOrEqual;
            comparison = std::make_shared<vk::UniqueSampler>(device->createSamplerUnique(sampler));
            Texture fallback(*this, gpu::SampledTexture::Type::Image2D);
            fallback.uploadRGBA8(1, 1, std::array<std::uint8_t, 4>{});
            dummy = std::move(fallback.image);
            std::clog << "Vulkan: " << props.deviceName.data() << '\n';
            return;
        }
    }
    throw std::runtime_error("No Vulkan 1.3 graphics queue with dynamic rendering");
}

std::uint32_t Context::memoryType(std::uint32_t mask, vk::MemoryPropertyFlags flags) const
{
    const auto props = physical.getMemoryProperties();
    for (unsigned int i = 0; i < props.memoryTypeCount; ++i)
        if ((mask & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    throw std::runtime_error("No compatible Vulkan memory type");
}

vk::UniqueCommandBuffer Context::begin() const
{
    auto buffers = device->allocateCommandBuffersUnique({ *pool, vk::CommandBufferLevel::ePrimary, 1 });
    buffers.front()->begin({ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
    return std::move(buffers.front());
}

void Context::submit(vk::CommandBuffer cmd) const
{
    cmd.end();
    vk::SubmitInfo info;
    info.setCommandBuffers(cmd);
    queue.submit(info);
    queue.waitIdle();
}

Storage::Storage(Context& c, std::size_t bytes, vk::BufferUsageFlags usage) :
    ctx(c), size(bytes)
{
    buffer = ctx.device->createBufferUnique({ {}, bytes, usage });
    auto req = ctx.device->getBufferMemoryRequirements(*buffer);
    using M = vk::MemoryPropertyFlagBits;
    auto type = ctx.memoryType(req.memoryTypeBits, M::eHostVisible | M::eHostCoherent);
    memory = ctx.device->allocateMemoryUnique({ req.size, type });
    ctx.device->bindBufferMemory(*buffer, *memory, 0);
    data = static_cast<std::byte*>(ctx.device->mapMemory(*memory, 0, bytes));
}

Storage::~Storage()
{
    ctx.device->unmapMemory(*memory);
}

bool Storage::overlaps(std::size_t begin, std::size_t end)
{
    for (auto& entry : pending)
    {
        if (auto ranges = entry.lock())
        {
            auto next = ranges->lower_bound(end);
            if (next != ranges->begin() && std::prev(next)->second > begin)
                return true;
        }
    }
    return false;
}

void Buffer::allocate(std::size_t size)
{
    using U = vk::BufferUsageFlagBits;
    auto usage = type() == Type::Vertex ? U::eVertexBuffer : type() == Type::Index ? U::eIndexBuffer : U::eUniformBuffer;
    storage = size ? std::make_shared<Storage>(ctx, size, usage) : nullptr;
}

void Buffer::setData(std::span<const std::byte> data, Usage)
{
    if (!storage || storage->size != data.size() || storage.use_count() != 1)
        allocate(data.size());
    setSubData(0, data);
}

void Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    if (data.empty())
        return;
    if (!storage || offset > storage->size || data.size() > storage->size - offset)
    {
        storage.reset();
        return;
    }
    // Earlier recorded draws must see their original contents until submission.
    if (storage->overlaps(offset, offset + data.size()))
    {
        auto old = storage;
        allocate(old->size);
        if (data.size() != old->size)
            std::memcpy(storage->data, old->data, old->size);
    }
    if (type() == Type::Index)
    {
        const auto first = offset / Storage::BlockSize;
        const auto last = (offset + data.size() - 1) / Storage::BlockSize;
        for (auto* cache : { &storage->bounds16, &storage->bounds32 })
            if (!cache->empty())
                std::fill(cache->begin() + first, cache->begin() + last + 1, Storage::IndexBounds{});
    }
    std::memcpy(storage->data + offset, data.data(), data.size());
}

namespace
{
class Device final : public gpu::Device, private gpu::TargetOperations
{
    Context ctx;
    gpu::TargetOperations& targets() override { return *this; }
    bool requiresExplicitPasses() const noexcept override { return true; }
    int maxTextureSize() const noexcept override { return static_cast<int>(ctx.limits.maxImageDimension2D); }
    bool requiresUncompressedTextures() const noexcept override { return !ctx.compressionBC; }
    bool supportsBlockAlignedBC() const noexcept override { return ctx.compressionBC; }
    unsigned int maxSamples() const noexcept override { return ctx.multisample ? 4 : 1; }
    bool colorBufferHalfFloat() const noexcept override { return true; }
    std::size_t uniformBufferOffsetAlignment() const noexcept override { return ctx.limits.minUniformBufferOffsetAlignment; }
    bool needsRGBAExpansion(engine::PixelFormat format, bool) const override
    {
        using F = engine::PixelFormat;
        return format == F::RGB || format == F::BGR || format == F::sRGB ||
               format == F::Luminance || format == F::sLuminance || format == F::LumAlpha || format == F::sLumAlpha;
    }
    std::unique_ptr<gpu::CommandEncoder> createCommandEncoder(gpu::PipelineStateCache&, bool transparent) override
    {
        return createEncoder(ctx, transparent);
    }
    bool submit(std::unique_ptr<gpu::CommandBuffer> commands) override
    {
        auto* native = dynamic_cast<Commands*>(commands.get());
        if (!native || &native->ctx != &ctx)
            return false;
        ctx.submit(*native->cmd);
        return true;
    }
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type) override
    {
        return gpu::Buffer::SharedPtr(new Buffer(ctx, type), false);
    }
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type, std::size_t size, gpu::Buffer::Usage) override
    {
        if (!size)
            return {};
        auto buffer = createBuffer(type);
        static_cast<Buffer&>(*buffer).allocate(size);
        return buffer;
    }
    gpu::Buffer::SharedPtr createCheckedBuffer(gpu::Buffer::Type type, std::size_t size, gpu::Buffer::Usage usage) override
    {
        try
        {
            return createBuffer(type, size, usage);
        }
        catch (const vk::SystemError&)
        {
            return {};
        }
    }
    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int width, unsigned int height,
        gpu::Attachment attachments, int samples, bool hdr) override
    {
        using A = gpu::Attachment;
        if (!width || !height || width > ctx.limits.maxImageDimension2D || height > ctx.limits.maxImageDimension2D ||
            width > ctx.limits.maxFramebufferWidth || height > ctx.limits.maxFramebufferHeight ||
            (samples != 1 && (samples != 4 || !ctx.multisample || attachments == A::Depth)) ||
            (attachments != A::Depth && attachments != A::Color && attachments != (A::Color | A::Depth) &&
             attachments != (A::Color | A::Depth | A::Stencil) &&
             !(hdr && supportsMetering() && attachments == (A::Color | A::Depth | A::Stencil | A::Meter))))
            return nullptr;
        try
        {
            auto target = std::make_unique<Target>(ctx, width, height, attachments, samples, hdr);
            target->destination = makeBinding(reinterpret_cast<std::uintptr_t>(target.get()));
            return target;
        }
        catch (const vk::SystemError&)
        {
            return nullptr;
        }
    }
    std::unique_ptr<gpu::SamplerState> createSampler(const gpu::Sampler& desc) override
    {
        using S = gpu::Sampler;
        using A = vk::SamplerAddressMode;
        auto address = [](S::AddressMode mode)
        {
            switch (mode)
            {
            case S::AddressMode::Wrap: return A::eRepeat;
            case S::AddressMode::Mirror: return A::eMirroredRepeat;
            case S::AddressMode::BorderClamp: return A::eClampToBorder;
            default: return A::eClampToEdge;
            }
        };
        vk::SamplerCreateInfo info;
        info.addressModeU = address(desc.wrapS);
        info.addressModeW = info.addressModeU;
        info.addressModeV = address(desc.wrapT);
        info.minFilter = desc.minFilter == S::Filter::Linear ? vk::Filter::eLinear : vk::Filter::eNearest;
        info.magFilter = desc.magFilter == S::Filter::Linear ? vk::Filter::eLinear : vk::Filter::eNearest;
        info.mipmapMode = desc.mipFilter == S::MipFilter::Linear ? vk::SamplerMipmapMode::eLinear : vk::SamplerMipmapMode::eNearest;
        info.maxLod = desc.mipFilter == S::MipFilter::None ? 0.25f : VK_LOD_CLAMP_NONE;
        if (ctx.anisotropy && desc.anisotropy > 1)
        {
            info.anisotropyEnable = true;
            info.maxAnisotropy = std::min(static_cast<float>(desc.anisotropy), ctx.limits.maxSamplerAnisotropy);
        }
        auto sampler = std::make_unique<Sampler>(ctx);
        sampler->handle = std::make_shared<vk::UniqueSampler>(ctx.device->createSamplerUnique(info));
        return sampler;
    }
    std::unique_ptr<gpu::SampledTexture> createSampledTexture(gpu::SampledTexture::Type type, const gpu::Sampler&) override
    {
        return type == gpu::SampledTexture::Type::Cube ? nullptr : std::make_unique<Texture>(ctx, type);
    }
    std::unique_ptr<ShaderSourceProvider> createShaderSourceProvider() override { return createShaderSources(); }
    std::unique_ptr<gpu::ShaderProgram> createShaderProgram(const gpu::ShaderProgram::Sources& src,
                                                          gpu::ShaderProgram::Features features) override
    {
        const auto pairs = src.textureSamplers.size() + src.fallbackSamplers.size();
        const auto images = pairs + src.depthTexture.slot.specified() + (src.dataTexture.slot.specified() || src.fallbackData);
        if (src.vertex.empty() || src.fragment.empty() || src.vertex.size() % 4 || src.fragment.size() % 4 ||
            features.preferTextureGather || (src.compareDepth && (!src.depthTexture.slot.specified() || features.multisampleDepth)) ||
            (!src.specialization.empty() && src.specialization.size() != 16) ||
            images > Program::MaxImages || images > ctx.limits.maxPerStageDescriptorSampledImages ||
            pairs + src.compareDepth > ctx.limits.maxPerStageDescriptorSamplers ||
            src.uniformBlocks.size() > 1 || (!src.uniformBlocks.empty() &&
                (!src.uniformBlocks.front().size || src.uniformBlocks.front().size > ctx.limits.maxUniformBufferRange)))
            return nullptr;
        auto program = std::make_unique<Program>(ctx, src, features);
        return program->layout ? std::move(program) : nullptr;
    }
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor& desc) override
    {
        auto* shader = dynamic_cast<const Program*>(&desc.program);
        using Depth = gpu::RenderTarget::DepthFormat;
        using ColorFormat = gpu::RenderTarget::ColorFormat;
        const bool metered = desc.target.meter != ColorFormat::None;
        if (!shader || &shader->ctx != &ctx || (desc.target.samples != 1 && (desc.target.samples != 4 || !ctx.multisample)) ||
            (metered && (!supportsMetering() || desc.target.color == ColorFormat::None)) ||
            (desc.target.maskMeter && !metered) ||
            (desc.target.depth == Depth::None && (desc.target.color == ColorFormat::None || desc.state.depthTest || desc.state.depthMask)) ||
            (desc.stencil != gpu::StencilMode::Disabled && desc.target.depth != Depth::Depth24Stencil8) ||
            desc.vertices.attributes.size() > ctx.limits.maxVertexInputBindings ||
            desc.vertices.attributes.size() > ctx.limits.maxVertexInputAttributes)
            return nullptr;
        try
        {
            auto pipeline = std::make_unique<Pipeline>(desc, *shader);
            return pipeline->handle ? std::move(pipeline) : nullptr;
        }
        catch (const vk::SystemError& error)
        {
            if (metered && !shader->compareDepth)
                ctx.meterFailed = true;
            std::cerr << "Vulkan render pipeline creation failed: " << error.what() << '\n';
            return nullptr;
        }
    }
    gpu::RenderTarget* renderTarget(std::uintptr_t value) const override
    {
        return reinterpret_cast<Target*>(value);
    }
    bool bind(std::uintptr_t, bool) override { return false; }
    bool beginPass(std::uintptr_t, const gpu::PassLoad&) override { return false; }
    bool supportsMetering() const override { return ctx.independentBlend && !ctx.meterFailed; }
    void setMetering(bool) override {}
    void setMeterWrites(bool enabled) override { ctx.meterWrites = enabled; }
    void setViewport(int, int, int, int) override {}
    std::array<float, 2> depthRange() const override { return { 0, 1 }; }
    void setDepthRange(float, float) override {}
    void clearAttachments(gpu::Attachment, const std::array<float, 4>&) override {}
    void setVertexConstant(unsigned int, float, float, float, float) override {}
    void setVertexConstant(unsigned int, const Color&) override {}
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format format, int w, int h, gpu::Sampler sampler,
                                                       std::span<const gpu::DataTexture::Region> regions) override
    {
        if (w <= 0 || h <= 0 || w > maxTextureSize() || h > maxTextureSize())
            return nullptr;
        try
        {
            auto result = std::make_unique<DataTexture>(ctx, format, w, h);
            if (format != gpu::DataTexture::Format::RGBA32F)
                result->sampler = createSampler(sampler);
            for (const auto& region : regions)
                result->update(region);
            return result;
        }
        catch (const vk::SystemError&)
        {
            return nullptr;
        }
    }
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override
    {
        try
        {
            return createReadback(ctx);
        }
        catch (const vk::SystemError&)
        {
            return nullptr;
        }
    }
    bool readRGBA8(const gpu::RenderTarget& source, int x, int y, int w, int h, std::byte* output) override
    {
        return source.binding().belongsTo(targets()) && readRegion(source, x, y, w, h, output);
    }
};
} // namespace

std::unique_ptr<gpu::Device> createDevice()
{
    try
    {
        return std::make_unique<Device>();
    }
    catch (const std::exception& e)
    {
        std::cerr << "Vulkan initialization failed: " << e.what() << '\n';
        return nullptr;
    }
}

} // namespace celestia::vulkan
