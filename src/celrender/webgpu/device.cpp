// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <iterator>
#include <new>
#include <span>
#include <utility>

#include <celengine/shadersource.h>
#include <celimage/pixelformat.h>

namespace celestia::webgpu
{

std::unique_ptr<ShaderSourceProvider> createShaderSources(bool, bool);

static wgpu::Future popErrorScope(const wgpu::Device& device, bool& valid)
{
    return device.PopErrorScope(wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message)
        {
            valid = status == wgpu::PopErrorScopeStatus::Success && type == wgpu::ErrorType::NoError;
            if (!valid)
                std::cerr << "Dawn error: " << std::string_view(message) << '\n';
        });
}

bool endErrorScope(const wgpu::Instance& instance, const wgpu::Device& device)
{
    bool valid = false;
    auto request = popErrorScope(device, valid);
    return instance.WaitAny(request, UINT64_MAX) == wgpu::WaitStatus::Success && valid;
}

void Buffer::allocate(std::size_t bytes)
{
    size = bytes;
    handle = nullptr;
    indexData.reset();
    pending.clear();
    bounds16.clear();
    bounds32.clear();
    if (bytes == 0 || bytes > maxSize || bytes % (type() == Type::Index ? 2 : 4) != 0)
        return;
    // Round odd uint16 counts up to a full WebGPU word.
    const auto padding = bytes % 4;
    if (padding > maxSize - bytes)
        return;
    wgpu::BufferDescriptor desc;
    desc.size = static_cast<std::uint64_t>(bytes) + padding;
    desc.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc;
    switch (type())
    {
    case Type::Vertex:
        desc.usage |= wgpu::BufferUsage::Vertex;
        if (storage)
            desc.usage |= wgpu::BufferUsage::Storage;
        break;
    case Type::Index:
        if (desc.size > SIZE_MAX)
            return;
        indexData.reset(new (std::nothrow) std::byte[desc.size]{});
        if (!indexData)
            return;
        desc.usage |= wgpu::BufferUsage::Index;
        break;
    case Type::Uniform: desc.usage |= wgpu::BufferUsage::Uniform; break;
    }
    owner.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
    handle = owner.CreateBuffer(&desc);
    if (!endErrorScope(instance, owner))
        handle = nullptr;
}

void Buffer::setData(std::span<const std::byte> data, Usage usage)
{
    // Split views can alternate upload sizes. Keep capacity but validate draws
    // against the latest upload; setSubData protects unsubmitted reads.
    if (usage == Usage::Stream && type() == Type::Vertex && handle && data.size() <= handle.GetSize())
        size = data.size();
    else
        allocate(data.size());
    setSubData(0, data);
}

void Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    if (!handle || data.empty())
        return;
    const auto alignment = indexData ? 2u : 4u;
    if (offset % alignment != 0 || data.size() % alignment != 0 || offset > size || data.size() > size - offset)
    {
        // A failed write must not leave stale data available for the next draw.
        handle = nullptr;
        return;
    }
    const auto last = offset + data.size();
    if (indexData)
    {
        for (auto* bounds : { &bounds16, &bounds32 })
            if (!bounds->empty())
                std::fill(bounds->begin() + offset / BlockSize, bounds->begin() + (last - 1) / BlockSize + 1, IndexBounds{});
        std::memcpy(indexData.get() + offset, data.data(), data.size());
    }
    bool overlaps = false;
    for (std::size_t i = 0; i < pending.size();)
    {
        auto ranges = pending[i].lock();
        if (!ranges)
        {
            std::swap(pending[i], pending.back());
            pending.pop_back();
            continue;
        }
        auto it = ranges->lower_bound(last);
        if (it != ranges->begin() && std::prev(it)->second > offset)
        {
            overlaps = true;
            break;
        }
        ++i;
    }
    if (overlaps)
    {
        // Queue writes precede submission. Preserve storage already referenced by a draw.
        pending.clear();
        auto previous = std::move(handle);
        wgpu::BufferDescriptor desc;
        desc.size = previous.GetSize();
        desc.usage = previous.GetUsage();
        owner.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        handle = owner.CreateBuffer(&desc);
        if (!endErrorScope(instance, owner) || !handle)
        {
            handle = nullptr;
            return;
        }
        if (data.size() != size)
        {
            auto encoder = owner.CreateCommandEncoder();
            encoder.CopyBufferToBuffer(previous, 0, handle, 0, desc.size);
            auto copy = encoder.Finish();
            owner.GetQueue().Submit(1, &copy);
        }
    }
    if (indexData)
    {
        // Preserve the neighboring index when updating half a WebGPU word.
        const auto end = (offset + data.size() + 3) & ~std::size_t{ 3 };
        offset -= offset % 4;
        data = { indexData.get() + offset, end - offset };
    }
    owner.GetQueue().WriteBuffer(handle, offset, data.data(), data.size());
}

Target::Layout Target::layout() const
{
    auto format = useFloatColor() ? ColorFormat::RGBA16F : ColorFormat::RGBA8;
    if (attachments == Attachment::Depth)
        format = ColorFormat::None;
    if (bgra)
        format = ColorFormat::BGRA8;
    return { format, hasMeter() ? ColorFormat::RGBA16F : ColorFormat::None, depthFormat, samples() };
}

wgpu::Texture colorTexture(const gpu::RenderTarget& target)
{
    auto* native = dynamic_cast<const Target*>(&target);
    return native ? native->texture : nullptr;
}

wgpu::Texture depthTexture(const gpu::RenderTarget& target)
{
    auto* native = dynamic_cast<const Target*>(&target);
    return native ? native->depthTexture : nullptr;
}

namespace
{
using Format = gpu::RenderTarget::ColorFormat;

wgpu::TextureFormat colorFormat(Format format)
{
    if (format == Format::BGRA8)
        return wgpu::TextureFormat::BGRA8Unorm;
    return format == Format::RGBA16F ? wgpu::TextureFormat::RGBA16Float : wgpu::TextureFormat::RGBA8Unorm;
}

wgpu::TextureFormat depthFormat(gpu::RenderTarget::DepthFormat format)
{
    using Depth = gpu::RenderTarget::DepthFormat;
    switch (format)
    {
    case Depth::Depth24: return wgpu::TextureFormat::Depth24Plus;
    case Depth::Depth24Stencil8: return wgpu::TextureFormat::Depth24PlusStencil8;
    case Depth::Depth32Float: return wgpu::TextureFormat::Depth32Float;
    case Depth::Depth32FloatStencil8: return wgpu::TextureFormat::Depth32FloatStencil8;
    default: return wgpu::TextureFormat::Undefined;
    }
}

class PixelReadback final : public gpu::PixelReadback
{
public:
    PixelReadback(gpu::Device& owner, const wgpu::Instance& instance, const wgpu::Device& device,
                  wgpu::Buffer buffer) :
        m_owner(owner), m_instance(instance), m_device(device), m_buffer(std::move(buffer)) {}

    ~PixelReadback() override
    {
        if (pending())
        {
            // Unmapping cancels the request, but WaitAnyOnly events still need to be retired.
            m_buffer.Unmap();
            m_instance.WaitAny(m_future, UINT64_MAX);
        }
    }

    bool start(const gpu::RenderTarget& source) override
    {
        auto texture = colorTexture(source);
        if (pending() || !source.binding().belongsTo(m_owner.targets()) || !texture ||
            texture.GetFormat() != wgpu::TextureFormat::RGBA8Unorm ||
            !(texture.GetUsage() & wgpu::TextureUsage::CopySrc))
            return false;
        auto encoder = m_device.CreateCommandEncoder();
        wgpu::TexelCopyTextureInfo src;
        src.texture = texture;
        wgpu::TexelCopyBufferInfo dst;
        dst.buffer = m_buffer;
        const wgpu::Extent3D size{ 1, 1, 1 };
        encoder.CopyTextureToBuffer(&src, &dst, &size);
        auto commands = encoder.Finish();
        m_device.GetQueue().Submit(1, &commands);
        m_future = m_buffer.MapAsync(wgpu::MapMode::Read, 0, sizeof(Pixel), wgpu::CallbackMode::WaitAnyOnly,
                                     [](wgpu::MapAsyncStatus, wgpu::StringView) {});
        return pending();
    }

    bool pending() const override { return m_future.id != 0; }

    Status poll(Pixel& pixel) override
    {
        if (!pending())
            return Status::Failed;
        const auto status = m_instance.WaitAny(m_future, 0);
        if (status == wgpu::WaitStatus::TimedOut)
            return Status::Pending;
        m_future = {};
        if (status != wgpu::WaitStatus::Success || m_buffer.GetMapState() != wgpu::BufferMapState::Mapped)
            return Status::Failed;
        std::memcpy(pixel.data(), m_buffer.GetConstMappedRange(), sizeof(pixel));
        m_buffer.Unmap();
        return Status::Ready;
    }

private:
    gpu::Device& m_owner;
    wgpu::Instance m_instance;
    wgpu::Device m_device;
    wgpu::Buffer m_buffer;
    wgpu::Future m_future{};
};

class Device final : public gpu::Device, private gpu::TargetOperations
{
public:
    Device(const Context& context, const wgpu::Limits& limits) :
        m_instance(context.instance), m_device(context.device), m_lost(m_device.GetLostFuture()), m_limits(limits),
        m_bc(m_device.HasFeature(wgpu::FeatureName::TextureCompressionBC))
    {
        wgpu::BufferDescriptor desc;
        desc.size = sizeof(float);
        desc.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        m_meter.scale = m_device.CreateBuffer(&desc);
        if (!endErrorScope(m_instance, m_device))
            m_meter.scale = nullptr;
    }

    int maxTextureSize() const noexcept override { return static_cast<int>(m_limits.maxTextureDimension2D); }
    bool requiresUncompressedTextures() const noexcept override { return !m_bc; }
    bool supportsBlockAlignedBC() const noexcept override { return m_bc; }
    unsigned int maxSamples() const noexcept override { return 4; }
    bool requiresExplicitPasses() const noexcept override { return true; }
    void configureReverseZ(bool enable) override
    {
        m_reversedDepth = enable && m_device.HasFeature(wgpu::FeatureName::Depth32FloatStencil8);
    }
    bool reversedDepth() const noexcept override { return m_reversedDepth; }
    bool supportsCompute() const noexcept override { return m_limits.maxComputeInvocationsPerWorkgroup != 0; }
    std::size_t storageBufferOffsetAlignment() const noexcept override
    {
        return supportsCompute() ? m_limits.minStorageBufferOffsetAlignment : 0;
    }
    bool colorBufferHalfFloat() const noexcept override { return true; }
    bool needsRGBAExpansion(engine::PixelFormat format, bool) const override
    {
        using F = engine::PixelFormat;
        return format == F::RGB || format == F::BGR || format == F::sRGB ||
               format == F::Luminance || format == F::sLuminance ||
               format == F::LumAlpha || format == F::sLumAlpha;
    }
    std::size_t uniformBufferOffsetAlignment() const noexcept override { return m_limits.minUniformBufferOffsetAlignment; }
    gpu::TargetOperations& targets() override { return *this; }

    bool isLost() const { return m_instance.WaitAny(m_lost, 0) != wgpu::WaitStatus::TimedOut; }

    std::unique_ptr<Target> configure(const wgpu::Surface& surface, unsigned int width, unsigned int height, int samples)
    {
        if (width > m_limits.maxTextureDimension2D || height > m_limits.maxTextureDimension2D)
            return nullptr;
        auto config = surfaceConfiguration(surface, m_device.GetAdapter());
        if (!config)
            return nullptr;
        config->device = m_device;
        config->width = width;
        config->height = height;
        auto target = std::make_unique<Target>(width, height, false, samples);
        target->bgra = config->format == wgpu::TextureFormat::BGRA8Unorm;
        if (target->isMultisample())
        {
            wgpu::TextureDescriptor desc;
            desc.size = { width, height, 1 };
            desc.format = config->format;
            desc.sampleCount = samples;
            desc.usage = wgpu::TextureUsage::RenderAttachment;
            m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
            if (auto color = m_device.CreateTexture(&desc))
                target->multisampleColor = color.CreateView();
            if (!endErrorScope(m_instance, m_device) || !target->multisampleColor)
                return nullptr;
        }
        m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
        surface.Configure(&*config);
        if (!endErrorScope(m_instance, m_device))
        {
            // Dawn associates the device before validating the configuration.
            surface.Unconfigure();
            return nullptr;
        }
        target->destination = makeBinding(reinterpret_cast<std::uintptr_t>(target.get()));
        return target;
    }

    std::unique_ptr<gpu::CommandEncoder> createCommandEncoder(gpu::PipelineStateCache&, bool transparent) override
    {
        return createEncoder(*this, m_device, transparent, m_meter);
    }

    bool submit(std::unique_ptr<gpu::CommandBuffer> commands) override
    {
        auto* native = dynamic_cast<Commands*>(commands.get());
        if (!native || native->owner.Get() != m_device.Get() || !native->handle)
            return false;
        if (native->preparation)
        {
            const wgpu::CommandBuffer ordered[]{native->preparation, native->handle};
            m_device.GetQueue().Submit(2, ordered);
        }
        else
        {
            m_device.GetQueue().Submit(1, &native->handle);
        }
        return true;
    }

    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type) override
    {
        return gpu::Buffer::SharedPtr(new Buffer(m_instance, m_device, type, m_limits.maxBufferSize), false);
    }

    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type type, std::size_t size, gpu::Buffer::Usage) override
    {
        auto buffer = createBuffer(type);
        auto& native = static_cast<Buffer&>(*buffer);
        native.allocate(size);
        if (!native.handle)
            return {};
        return buffer;
    }

    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int width, unsigned int height,
        gpu::Attachment attachments, int samples, bool hdr) override
    {
        using A = gpu::Attachment;
        if ((attachments != A::Depth && attachments != A::Color && attachments != (A::Color | A::Depth) &&
             attachments != (A::Color | A::Depth | A::Stencil) &&
             !(hdr && supportsMetering() && attachments == (A::Color | A::Depth | A::Stencil | A::Meter))) ||
            (samples != 1 && samples != 4) || (samples > 1 && attachments == A::Depth) || !width || !height ||
            width > m_limits.maxTextureDimension2D || height > m_limits.maxTextureDimension2D)
            return nullptr;
        auto target = std::make_unique<Target>(width, height, hdr, samples);
        target->attachments = attachments;
        target->destination = makeBinding(reinterpret_cast<std::uintptr_t>(target.get()));
        wgpu::TextureDescriptor desc;
        desc.size = { width, height, 1 };
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        if (attachments != A::Depth)
        {
            desc.format = colorFormat(target->layout().color);
            desc.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc;
            target->texture = m_device.CreateTexture(&desc);
            if (util::is_set(attachments, A::Meter))
            {
                auto meter = m_device.CreateTexture(&desc);
                if (meter)
                    target->meter = meter.CreateView();
            }
            if (target->isMultisample())
            {
                desc.sampleCount = target->samples();
                desc.usage = wgpu::TextureUsage::RenderAttachment;
                if (auto color = m_device.CreateTexture(&desc))
                    target->multisampleColor = color.CreateView();
                if (target->meter)
                {
                    if (auto meter = m_device.CreateTexture(&desc))
                        target->multisampleMeter = meter.CreateView();
                }
            }
        }
        auto& depth = target->depthTexture;
        if (attachments != A::Color)
        {
            target->depthFormat = gpu::RenderTarget::selectDepthFormat(attachments, reversedDepth());
            desc.format = depthFormat(target->depthFormat);
            desc.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
            depth = m_device.CreateTexture(&desc);
        }
        if (!endErrorScope(m_instance, m_device) || (attachments != A::Depth && !target->texture) ||
            (attachments != A::Color && !depth) || (util::is_set(attachments, A::Meter) && !target->meter) ||
            (target->isMultisample() && (!target->multisampleColor || (target->meter && !target->multisampleMeter))))
            return nullptr;
        if (target->texture)
            target->view = target->texture.CreateView();
        if (depth)
        {
            target->depth = depth.CreateView();
            if (util::is_set(attachments, A::Stencil))
            {
                wgpu::TextureViewDescriptor view;
                view.aspect = wgpu::TextureAspect::DepthOnly;
                target->sampledDepth = depth.CreateView(&view);
            }
            else
            {
                target->sampledDepth = target->depth;
            }
        }
        return target;
    }

    std::unique_ptr<gpu::SamplerState> createSampler(const gpu::Sampler& sampler) override
    {
        using S = gpu::Sampler;
        using Mode = S::AddressMode;
        if (sampler.wrapS == Mode::BorderClamp || sampler.wrapT == Mode::BorderClamp)
            return nullptr;
        auto address = [](Mode mode)
        {
            if (mode == Mode::Wrap)
                return wgpu::AddressMode::Repeat;
            return mode == Mode::Mirror ? wgpu::AddressMode::MirrorRepeat : wgpu::AddressMode::ClampToEdge;
        };
        wgpu::SamplerDescriptor desc;
        desc.addressModeU = address(sampler.wrapS);
        desc.addressModeV = address(sampler.wrapT);
        desc.addressModeW = desc.addressModeU;
        desc.minFilter = sampler.minFilter == S::Filter::Linear ? wgpu::FilterMode::Linear : wgpu::FilterMode::Nearest;
        desc.magFilter = sampler.magFilter == S::Filter::Linear ? wgpu::FilterMode::Linear : wgpu::FilterMode::Nearest;
        if (sampler.mipFilter == S::MipFilter::None)
        {
            // Keep minification distinct from magnification while rounding to mip zero.
            desc.mipmapFilter = wgpu::MipmapFilterMode::Nearest;
            desc.lodMaxClamp = 0.25f;
        }
        else if (sampler.mipFilter == S::MipFilter::Linear)
        {
            desc.mipmapFilter = wgpu::MipmapFilterMode::Linear;
        }
        if (sampler.anisotropy > 1)
        {
            if (sampler.minFilter != S::Filter::Linear || sampler.magFilter != S::Filter::Linear ||
                sampler.mipFilter != S::MipFilter::Linear)
                return nullptr;
            desc.maxAnisotropy = std::min(sampler.anisotropy, 16);
        }
        auto result = std::make_unique<Sampler>();
        result->owner = m_device;
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        result->handle = m_device.CreateSampler(&desc);
        if (!endErrorScope(m_instance, m_device))
            result->handle = nullptr;
        return result;
    }

    std::unique_ptr<ShaderSourceProvider> createShaderSourceProvider() override
    {
        return createShaderSources(m_meter.scale != nullptr, reversedDepth());
    }
    std::unique_ptr<gpu::ShaderProgram> createShaderProgram(const gpu::ShaderProgram::Sources&,
                                                           gpu::ShaderProgram::Features) override;
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor&) override;
    std::unique_ptr<gpu::ComputePipeline> createComputePipeline(const gpu::ComputePipelineDescriptor& desc) override
    {
        if (!supportsCompute() || !desc.valid())
            return nullptr;
        return webgpu::createComputePipeline(m_instance, m_device, m_limits, desc, targets());
    }

    gpu::Buffer::SharedPtr createStorageBuffer(std::size_t size) override
    {
        if (!supportsCompute() || !size || size % 4 || size > m_limits.maxBufferSize)
            return {};
        auto buffer = createBuffer(gpu::Buffer::Type::Vertex);
        auto& native = static_cast<Buffer&>(*buffer);
        native.storage = true;
        native.allocate(size);
        if (!native.handle)
            return {};
        return buffer;
    }

private:
    gpu::RenderTarget* renderTarget(std::uintptr_t value) const override
    {
        return reinterpret_cast<Target*>(value);
    }

    // Offscreen encoders have no legacy immediate state or implicit framebuffer.
    bool bind(std::uintptr_t, bool) override { return false; }
    bool beginPass(std::uintptr_t, const gpu::PassLoad&) override { return false; }
    bool supportsMetering() const override { return m_meter.scale && !m_meter.failed; }
    void setMetering(bool enabled) override { m_meter.enabled = enabled; }
    void setMeterWrites(bool enabled) override { m_meter.writes = enabled; }
    void setViewport(int, int, int, int) override {}
    std::array<float, 2> depthRange() const override { return { 0, 1 }; }
    void setDepthRange(float, float) override {}
    void clearAttachments(gpu::Attachment, const std::array<float, 4>&) override {}
    void setVertexConstant(unsigned int, float, float, float, float) override {}
    void setVertexConstant(unsigned int, const Color&) override {}
    std::unique_ptr<gpu::SampledTexture> createSampledTexture(gpu::SampledTexture::Type type, const gpu::Sampler&) override
    {
        if (type == gpu::SampledTexture::Type::Cube)
            return nullptr;
        auto limit = type == gpu::SampledTexture::Type::Volume ? m_limits.maxTextureDimension3D : m_limits.maxTextureDimension2D;
        return std::make_unique<SampledTexture>(m_instance, m_device, type, limit, m_mipmaps);
    }
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format format, int width, int height,
                                                       gpu::Sampler sampler, std::span<const gpu::DataTexture::Region> initial) override
    {
        return makeDataTexture(format, width, height, sampler, initial, false);
    }

    std::unique_ptr<gpu::DataTexture> createStorageTexture(int width, int height, gpu::Sampler sampler) override
    {
        if (!supportsCompute())
            return nullptr;
        return makeDataTexture(gpu::DataTexture::Format::RGBA16F, width, height, sampler, {}, true);
    }

    std::unique_ptr<gpu::DataTexture> makeDataTexture(gpu::DataTexture::Format format, int width, int height,
                                                     gpu::Sampler sampler, std::span<const gpu::DataTexture::Region> initial,
                                                     bool storage)
    {
        using Format = gpu::DataTexture::Format;
        if (width <= 0 || height <= 0 ||
            static_cast<unsigned>(width) > m_limits.maxTextureDimension2D ||
            static_cast<unsigned>(height) > m_limits.maxTextureDimension2D)
            return nullptr;
        auto result = std::make_unique<DataTexture>();
        result->owner = m_device;
        wgpu::TextureDescriptor desc;
        desc.size = { static_cast<unsigned>(width), static_cast<unsigned>(height), 1 };
        switch (format)
        {
        case Format::R8: desc.format = wgpu::TextureFormat::R8Unorm; break;
        case Format::RG8: desc.format = wgpu::TextureFormat::RG8Unorm; break;
        case Format::RGBA16F: desc.format = wgpu::TextureFormat::RGBA16Float; break;
        case Format::RGBA32F: desc.format = wgpu::TextureFormat::RGBA32Float; break;
        }
        if (format != Format::RGBA32F)
        {
            result->sampler = createSampler(sampler);
            if (!result->sampler || !result->sampler->isValid())
                return nullptr;
        }
        desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
        if (storage)
            desc.usage |= wgpu::TextureUsage::StorageBinding;
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        result->texture = m_device.CreateTexture(&desc);
        if (!endErrorScope(m_instance, m_device) || !result->texture)
            return nullptr;
        result->view = result->texture.CreateView();
        for (const auto& region : initial)
            result->update(region);
        return result;
    }
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override
    {
        wgpu::BufferDescriptor desc;
        desc.size = sizeof(gpu::PixelReadback::Pixel);
        desc.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        auto buffer = m_device.CreateBuffer(&desc);
        if (!endErrorScope(m_instance, m_device) || !buffer)
            return nullptr;
        return std::make_unique<PixelReadback>(*this, m_instance, m_device, std::move(buffer));
    }

    bool readRGBA8(const gpu::RenderTarget&, int, int, int, int, std::byte*) override;
    void releaseFrameReadback() override { m_frameReadback = nullptr; }

    wgpu::Instance m_instance;
    wgpu::Device m_device;
    wgpu::Future m_lost;
    wgpu::Limits m_limits;
    wgpu::Buffer m_frameReadback;
    MeterState m_meter;
    bool m_bc;
    bool m_reversedDepth{ false };
    std::shared_ptr<MipmapCache> m_mipmaps = std::make_shared<MipmapCache>();
};

bool Device::readRGBA8(const gpu::RenderTarget& source, int x, int y, int width, int height, std::byte* pixels)
{
    auto texture = colorTexture(source);
    if (!pixels || !source.binding().belongsTo(targets()) || !texture || texture.GetSampleCount() != 1 ||
        !(texture.GetUsage() & wgpu::TextureUsage::CopySrc) || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x > static_cast<int>(source.width()) - width || y > static_cast<int>(source.height()) - height)
        return false;
    const bool bgra = texture.GetFormat() == wgpu::TextureFormat::BGRA8Unorm;
    if (!bgra && texture.GetFormat() != wgpu::TextureFormat::RGBA8Unorm)
        return false;

    const auto rowBytes = static_cast<std::uint32_t>(width) * 4;
    const auto pitch = (rowBytes + 255u) & ~255u;
    const auto size = static_cast<std::size_t>(pitch) * height;
    if (size > m_limits.maxBufferSize)
        return false;
    if (!m_frameReadback || m_frameReadback.GetSize() != size)
    {
        wgpu::BufferDescriptor desc;
        desc.size = size;
        desc.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst;
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        auto buffer = m_device.CreateBuffer(&desc);
        if (!endErrorScope(m_instance, m_device) || !buffer)
            return false;
        m_frameReadback = std::move(buffer);
    }

    // Capture rectangles use a bottom-left origin, but movie rows are top-down.
    wgpu::TexelCopyTextureInfo src;
    src.texture = texture;
    src.origin = { static_cast<unsigned int>(x), source.height() - y - height, 0 };
    wgpu::TexelCopyBufferInfo dst;
    dst.buffer = m_frameReadback;
    dst.layout.bytesPerRow = pitch;
    const wgpu::Extent3D extent{ static_cast<unsigned int>(width), static_cast<unsigned int>(height), 1 };
    auto encoder = m_device.CreateCommandEncoder();
    encoder.CopyTextureToBuffer(&src, &dst, &extent);
    auto commands = encoder.Finish();
    m_device.GetQueue().Submit(1, &commands);
    auto future = m_frameReadback.MapAsync(wgpu::MapMode::Read, 0, size, wgpu::CallbackMode::WaitAnyOnly,
                                          [](wgpu::MapAsyncStatus, wgpu::StringView) {});
    if (m_instance.WaitAny(future, UINT64_MAX) != wgpu::WaitStatus::Success ||
        m_frameReadback.GetMapState() != wgpu::BufferMapState::Mapped)
        return false;

    auto* data = static_cast<const std::byte*>(m_frameReadback.GetConstMappedRange());
    for (int row = 0; row < height; ++row)
    {
        if (bgra)
        {
            for (unsigned int i = 0; i < rowBytes; i += 4)
            {
                pixels[i] = data[i + 2];
                pixels[i + 1] = data[i + 1];
                pixels[i + 2] = data[i];
                pixels[i + 3] = data[i + 3];
            }
        }
        else
        {
            std::memcpy(pixels, data, rowBytes);
        }
        pixels += rowBytes;
        data += pitch;
    }
    m_frameReadback.Unmap();
    return true;
}

std::unique_ptr<gpu::ShaderProgram>
Device::createShaderProgram(const gpu::ShaderProgram::Sources& sources, gpu::ShaderProgram::Features features)
{
    if (sources.vertex.empty() || sources.fragment.empty() ||
        sources.uniformBlocks.size() > 1 || !sources.outputs.empty() || !sources.attributes.empty() ||
        features.preferTextureGather)
        return nullptr;
    auto program = std::make_unique<Program>();
    program->sceneLight = sources.sceneLight;
    program->owner = m_device;
    std::vector<wgpu::BindGroupLayoutEntry> entries;
    for (const auto& pair : sources.textureSamplers)
    {
        const auto slot = pair.texture.index();
        const auto visibility = pair.vertexOnly ? wgpu::ShaderStage::Vertex
                                                : wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
        auto& texture = entries.emplace_back();
        texture.binding = slot;
        texture.visibility = visibility;
        texture.texture.sampleType = wgpu::TextureSampleType::Float;
        texture.texture.viewDimension = pair.volume ? wgpu::TextureViewDimension::e3D : wgpu::TextureViewDimension::e2D;
        auto& sampler = entries.emplace_back();
        sampler.binding = pair.sampler;
        sampler.visibility = visibility;
        sampler.sampler.type = wgpu::SamplerBindingType::Filtering;
        program->pairs.push_back({ slot, pair.sampler, pair.volume });
    }
    if (sources.depthTexture.slot.specified())
    {
        program->depth = sources.depthTexture.slot;
        auto& depth = entries.emplace_back();
        depth.binding = program->depth.index();
        depth.visibility = wgpu::ShaderStage::Fragment;
        depth.texture.sampleType = wgpu::TextureSampleType::Depth;
        depth.texture.multisampled = features.multisampleDepth;
        program->multisampleDepth = features.multisampleDepth;
        depth.texture.viewDimension = wgpu::TextureViewDimension::e2D;
        if (sources.compareDepth)
        {
            auto& sampler = entries.emplace_back();
            sampler.binding = program->depth.index() + 1;
            sampler.visibility = wgpu::ShaderStage::Fragment;
            sampler.sampler.type = wgpu::SamplerBindingType::Comparison;
        }
    }
    if (sources.dataTexture.slot.specified())
    {
        program->data = sources.dataTexture.slot;
        auto& data = entries.emplace_back();
        data.binding = program->data.index();
        data.visibility = wgpu::ShaderStage::Fragment;
        data.texture.sampleType = wgpu::TextureSampleType::UnfilterableFloat;
        data.texture.viewDimension = wgpu::TextureViewDimension::e2D;
    }
    if (sources.sceneLight)
    {
        auto& scale = entries.emplace_back();
        scale.binding = MeterState::Binding;
        scale.visibility = wgpu::ShaderStage::Fragment;
        scale.buffer.type = wgpu::BufferBindingType::Uniform;
        scale.buffer.minBindingSize = sizeof(float);
    }
    if (!sources.uniformBlocks.empty())
    {
        const auto& block = sources.uniformBlocks.front();
        if (!block.size || block.size > m_limits.maxUniformBufferBindingSize || block.slot >= m_limits.maxBindingsPerBindGroup)
            return nullptr;
        auto& uniform = entries.emplace_back();
        uniform.binding = block.slot;
        uniform.visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
        uniform.buffer.type = wgpu::BufferBindingType::Uniform;
        uniform.buffer.hasDynamicOffset = true;
        uniform.buffer.minBindingSize = block.size;
        program->uniform = block.slot;
        program->uniformSize = block.size;
    }
    auto compile = [&](std::string_view code)
    {
        wgpu::ShaderSourceWGSL source;
        source.code = code;
        wgpu::ShaderModuleDescriptor desc;
        desc.nextInChain = &source;
        return m_device.CreateShaderModule(&desc);
    };
    m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
    if (sources.compareDepth)
    {
        wgpu::SamplerDescriptor sampler;
        sampler.minFilter = sampler.magFilter = wgpu::FilterMode::Linear;
        sampler.compare = wgpu::CompareFunction::LessEqual;
        program->comparison = m_device.CreateSampler(&sampler);
    }
    // Validate the shader against the engine's slots before the first draw.
    wgpu::BindGroupLayoutDescriptor bindings;
    bindings.entryCount = entries.size();
    bindings.entries = entries.data();
    program->bindings = m_device.CreateBindGroupLayout(&bindings);
    wgpu::PipelineLayoutDescriptor layout;
    layout.bindGroupLayoutCount = entries.empty() ? 0 : 1;
    layout.bindGroupLayouts = &program->bindings;
    program->layout = m_device.CreatePipelineLayout(&layout);
    program->vertex = compile(sources.vertex);
    program->fragment = sources.fragment == sources.vertex ? program->vertex : compile(sources.fragment);
    if (!endErrorScope(m_instance, m_device) || !program->vertex || !program->fragment ||
        (sources.compareDepth && !program->comparison))
        return nullptr;
    return program;
}

std::unique_ptr<gpu::RenderPipeline> Device::createRenderPipeline(const gpu::PipelineDescriptor& desc)
{
    using V = gpu::VertexObject;
    using Depth = gpu::RenderTarget::DepthFormat;
    const bool metered = desc.target.meter != Format::None;
    auto* program = dynamic_cast<const Program*>(&desc.program);
    if (!program || program->owner.Get() != m_device.Get() || (desc.target.samples != 1 && desc.target.samples != 4) ||
        (metered && !supportsMetering()) || (desc.target.maskMeter && !metered) ||
        (desc.target.color == Format::None && desc.target.depth == Depth::None) ||
        (desc.target.depth == Depth::None && (desc.state.depthTest || desc.state.depthMask)) ||
        desc.vertices.attributes.size() > m_limits.maxVertexBuffers)
        return nullptr;
    const bool meterBudget = metered || m_meter.enabled;
    for (const auto& rejected : program->rejected)
        if ((!rejected->meterOnly || meterBudget) && rejected->matches(desc))
            return nullptr;
    wgpu::RenderPipelineDescriptor pipeline;
    pipeline.multisample.count = desc.target.samples;
    pipeline.layout = program->layout;
    if (desc.cullBackFaces)
        pipeline.primitive.cullMode = wgpu::CullMode::Back;
    if (desc.clockwise)
        pipeline.primitive.frontFace = wgpu::FrontFace::CW;
    switch (desc.vertices.primitive)
    {
    case V::Primitive::Lines: pipeline.primitive.topology = wgpu::PrimitiveTopology::LineList; break;
    case V::Primitive::Triangles: pipeline.primitive.topology = wgpu::PrimitiveTopology::TriangleList; break;
    case V::Primitive::LineStrip:
    case V::Primitive::TriangleStrip:
        pipeline.primitive.topology = desc.vertices.primitive == V::Primitive::LineStrip
            ? wgpu::PrimitiveTopology::LineStrip : wgpu::PrimitiveTopology::TriangleStrip;
        if (desc.vertices.indexType)
            pipeline.primitive.stripIndexFormat = *desc.vertices.indexType == V::IndexType::UnsignedShort
                ? wgpu::IndexFormat::Uint16 : wgpu::IndexFormat::Uint32;
        break;
    default: return nullptr;
    }
    wgpu::DepthStencilState depth;
    if (desc.target.depth != Depth::None)
    {
        // Depth-only shadow maps keep their own forward projection and comparison sampler.
        const bool reversed = reversedDepth() && desc.target.color != Format::None;
        depth.format = depthFormat(desc.target.depth);
        depth.depthCompare = wgpu::CompareFunction::Always;
        if (desc.state.depthTest && !desc.overwriteDepth)
            depth.depthCompare = reversed ? wgpu::CompareFunction::GreaterEqual : wgpu::CompareFunction::LessEqual;
        depth.depthWriteEnabled = desc.state.depthTest && desc.state.depthMask;
        if (desc.vertices.primitive == V::Primitive::Triangles || desc.vertices.primitive == V::Primitive::TriangleStrip)
        {
            depth.depthBias = reversed ? -desc.depthBias : desc.depthBias;
            depth.depthBiasSlopeScale = desc.target.color == Format::None ? desc.depthOnlySlopeBias : static_cast<float>(depth.depthBias);
        }
        if (desc.stencil != gpu::StencilMode::Disabled)
        {
            if (!desc.target.hasStencil())
                return nullptr;
            if (desc.stencil == gpu::StencilMode::Write)
                depth.stencilFront.passOp = wgpu::StencilOperation::Replace;
            else
                depth.stencilFront.compare = wgpu::CompareFunction::Equal;
            depth.stencilBack = depth.stencilFront;
        }
        pipeline.depthStencil = &depth;
    }
    // Each attribute gets a slot, so draws may change which attributes share a buffer.
    std::vector<wgpu::VertexAttribute> attributes(desc.vertices.attributes.size());
    std::vector<wgpu::VertexBufferLayout> layouts(attributes.size());
    for (std::size_t i = 0; i < attributes.size(); ++i)
    {
        const auto& attr = desc.vertices.attributes[i];
        if (attr.location < 0 || attr.stride < 0 || attr.stride % 4 || attr.offset % 4)
            return nullptr;
        if (attr.type == V::DataType::UnsignedByte && attr.normalized && attr.components == 4)
        {
            attributes[i].format = wgpu::VertexFormat::Unorm8x4;
        }
        else if (attr.type == V::DataType::Short && attr.normalized && attr.components == 4)
        {
            attributes[i].format = wgpu::VertexFormat::Snorm16x4;
        }
        else if (attr.type == V::DataType::UnsignedShort && !attr.normalized && attr.components == 2)
        {
            attributes[i].format = wgpu::VertexFormat::Uint16x2;
        }
        else if (attr.type == V::DataType::UnsignedShort && attr.normalized && attr.components == 4)
        {
            attributes[i].format = wgpu::VertexFormat::Unorm16x4;
        }
        else if (attr.type == V::DataType::Float && !attr.normalized && attr.components >= 1 && attr.components <= 4)
        {
            constexpr wgpu::VertexFormat formats[]{ wgpu::VertexFormat::Float32, wgpu::VertexFormat::Float32x2,
                                                    wgpu::VertexFormat::Float32x3, wgpu::VertexFormat::Float32x4 };
            attributes[i].format = formats[attr.components - 1];
        }
        else
        {
            return nullptr;
        }
        attributes[i].shaderLocation = attr.location;
        layouts[i].arrayStride = attr.stride ? attr.stride : attributeWidth(attr);
        layouts[i].stepMode = attr.perInstance ? wgpu::VertexStepMode::Instance : wgpu::VertexStepMode::Vertex;
        layouts[i].attributeCount = 1;
        layouts[i].attributes = &attributes[i];
    }
    pipeline.vertex.module = program->vertex;
    pipeline.vertex.bufferCount = layouts.size();
    pipeline.vertex.buffers = layouts.data();
    std::array<wgpu::ColorTargetState, 2> targets{};
    auto& target = targets[0];
    if (desc.stencil == gpu::StencilMode::Write)
        target.writeMask = wgpu::ColorWriteMask::None;
    wgpu::BlendState blend;
    if (desc.colorBlend)
    {
        using Factor = wgpu::BlendFactor;
        constexpr std::array factors{ Factor::Zero, Factor::One, Factor::Src, Factor::OneMinusSrc,
                                      Factor::SrcAlpha, Factor::OneMinusSrcAlpha, Factor::DstAlpha,
                                      Factor::OneMinusDstAlpha, Factor::Dst, Factor::OneMinusDst,
                                      Factor::SrcAlphaSaturated };
        blend.color.srcFactor = factors[static_cast<unsigned int>(desc.colorBlend->source)];
        blend.color.dstFactor = factors[static_cast<unsigned int>(desc.colorBlend->destination)];
        blend.alpha.srcFactor = Factor::Zero;
        blend.alpha.dstFactor = Factor::One;
        target.blend = &blend;
    }
    else if (desc.state.blend != gpu::Blend::Disabled)
    {
        using Factor = wgpu::BlendFactor;
        const bool alpha = desc.state.blend == gpu::Blend::Alpha;
        const bool over = alpha || desc.state.blend == gpu::Blend::PremultipliedAlpha;
        const bool additiveAlpha = desc.state.blend == gpu::Blend::AdditiveAlpha;
        const bool multiply = desc.state.blend == gpu::Blend::Multiply;
        if (!over && !additiveAlpha && !multiply && desc.state.blend != gpu::Blend::Additive)
            return nullptr;
        blend.color.srcFactor = alpha || additiveAlpha ? Factor::SrcAlpha : Factor::One;
        blend.color.dstFactor = over ? Factor::OneMinusSrcAlpha : Factor::One;
        if (multiply)
        {
            blend.color.srcFactor = Factor::Zero;
            blend.color.dstFactor = Factor::Src;
        }
        blend.alpha.srcFactor = over && desc.transparentBackground ? Factor::One : Factor::Zero;
        blend.alpha.dstFactor = over && desc.transparentBackground ? Factor::OneMinusSrcAlpha : Factor::One;
        target.blend = &blend;
    }
    wgpu::FragmentState fragment;
    fragment.module = program->fragment;
    if (desc.target.color != Format::None)
    {
        target.format = colorFormat(desc.target.color);
        fragment.targetCount = 1;
        fragment.targets = targets.data();
    }
    pipeline.fragment = &fragment;
    auto createPipeline = [&]()
    {
        m_device.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
        m_device.PushErrorScope(wgpu::ErrorFilter::Internal);
        m_device.PushErrorScope(wgpu::ErrorFilter::Validation);
        auto handle = m_device.CreateRenderPipeline(&pipeline);
        // Collect all three results in one wait when the native compiler completes synchronously.
        bool valid{}, compiled{}, allocated{};
        wgpu::FutureWaitInfo scopes[] = {
            { popErrorScope(m_device, valid) },
            { popErrorScope(m_device, compiled) },
            { popErrorScope(m_device, allocated) },
        };
        auto* end = std::end(scopes);
        while (end != scopes)
        {
            if (m_instance.WaitAny(end - scopes, scopes, UINT64_MAX) != wgpu::WaitStatus::Success)
                return wgpu::RenderPipeline{};
            end = std::remove_if(scopes, end, [](const auto& scope) { return scope.completed; });
        }
        if (!allocated || !compiled || !valid)
            handle = nullptr;
        // Dropping the meter frees memory, but cannot fix an ordinary shader rejection.
        if (!handle && metered && !program->comparison && (!allocated || fragment.targetCount == 2))
            m_meter.failed = true;
        else if (!handle && fragment.targetCount == 1)
            program->rejected.push_back(std::make_unique<Program::RejectedPipeline>(desc, !allocated && meterBudget));
        return handle;
    };
    auto result = std::make_unique<Pipeline>(desc, *program);
    result->handle = createPipeline();
    if (!result->handle)
        return nullptr;
    // One logical scene layout alternates between ordinary and measurement frames.
    if (metered)
    {
        targets[1] = target;
        targets[1].format = colorFormat(desc.target.meter);
        if (!program->sceneLight || desc.target.maskMeter)
            targets[1].writeMask = wgpu::ColorWriteMask::None;
        fragment.targetCount = 2;
        result->metered = createPipeline();
        if (!result->metered)
            return nullptr;
    }
    return result;
}
} // namespace

std::unique_ptr<gpu::Device> createDevice(const Context& context)
{
    wgpu::Limits limits;
    if (!context.instance || !context.device || context.device.GetLimits(&limits) != wgpu::Status::Success)
        return nullptr;
    return std::make_unique<Device>(context, limits);
}

Surface::Surface(gpu::Device& device, wgpu::Surface surface) :
    m_device(device), m_surface(std::move(surface))
{}

Surface::~Surface()
{
    unconfigure();
}

void Surface::unconfigure()
{
    m_pending = false;
    m_status = FrameStatus::Skip;
    if (m_target)
    {
        m_target.reset();
        m_surface.Unconfigure();
    }
}

void Surface::setSurface(wgpu::Surface surface)
{
    unconfigure();
    m_surface = std::move(surface);
}

FrameResult Surface::acquire(unsigned int width, unsigned int height, int samples)
{
    auto result = prepare(width, height, samples);
    if (result.status != FrameStatus::Ready)
        return result;
    if (!acquireDrawable())
        return { m_status };
    result.frame.source = nullptr;
    return result;
}

FrameResult Surface::prepare(unsigned int width, unsigned int height, int samples)
{
    if (!m_surface || !width || !height || (samples != 1 && samples != 4) ||
        m_pending || (m_target && m_target->texture))
        return {};

    auto* native = dynamic_cast<Device*>(&m_device);
    if (!native)
        return {};
    if (native->isLost())
    {
        unconfigure();
        return { FrameStatus::DeviceLost };
    }

    if (!m_target || m_target->width() != width || m_target->height() != height || m_target->samples() != samples)
    {
        unconfigure();
        m_target = native->configure(m_surface, width, height, samples);
        if (!m_target)
            return { native->isLost() ? FrameStatus::DeviceLost : FrameStatus::Error };
    }

    m_pending = true;
    m_status = FrameStatus::Skip;
    return { FrameStatus::Ready, { m_target->binding(), static_cast<int>(width), static_cast<int>(height), 0, samples, this } };
}

bool Surface::acquireDrawable()
{
    if (std::exchange(m_pending, false))
        m_status = fetchDrawable();
    return m_status == FrameStatus::Ready;
}

FrameStatus Surface::fetchDrawable()
{
    using Status = wgpu::SurfaceGetCurrentTextureStatus;
    wgpu::SurfaceTexture frame;
    m_surface.GetCurrentTexture(&frame);
    // Dawn can return SuccessOptimal with an error texture after device loss.
    if (static_cast<Device&>(m_device).isLost())
    {
        unconfigure();
        return FrameStatus::DeviceLost;
    }
    switch (frame.status)
    {
    case Status::SuccessOptimal:
    case Status::SuccessSuboptimal:
        break;
    case Status::Timeout:
        return FrameStatus::Skip;
    case Status::Outdated:
        unconfigure();
        return FrameStatus::Skip;
    case Status::Lost:
        setSurface(nullptr);
        return FrameStatus::SurfaceLost;
    default:
        unconfigure();
        return FrameStatus::Error;
    }

    m_target->texture = std::move(frame.texture);
    m_target->view = m_target->texture.CreateView();
    m_target->clearOnFirstPass = m_target->isMultisample();
    return FrameStatus::Ready;
}

void Surface::discard()
{
    m_pending = false;
    // Dropping our texture reference alone leaves Dawn's drawable acquired.
    if (m_target && m_target->texture)
        unconfigure();
}

bool Surface::present()
{
    m_pending = false;
    if (!m_target || !m_target->texture)
        return false;

    const bool success = m_surface.Present() == wgpu::Status::Success;
    m_status = FrameStatus::Skip;
    m_target->view = nullptr;
    m_target->texture = nullptr;
    if (!success)
        unconfigure();
    return success;
}

} // namespace celestia::webgpu
