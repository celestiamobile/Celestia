// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <new>

#include <celimage/pixelformat.h>
#include <celrender/offscreenshaders.h>

namespace celestia::d3d12
{

constexpr std::size_t MaxPending = 3;

bool Context::initialize()
{
    D3D12_COMMAND_QUEUE_DESC desc{};
    D3D12_FEATURE_DATA_SHADER_MODEL model{ D3D_SHADER_MODEL_6_0 };
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) ||
        FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) ||
        model.HighestShaderModel < D3D_SHADER_MODEL_6_0 ||
        FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&handle))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
        return false;

    maxSamples = 4;
    for (auto format : { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
                         DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D24_UNORM_S8_UINT })
    {
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{ format, 4, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0 };
        if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof(levels))) ||
            !levels.NumQualityLevels)
            maxSamples = 1;
    }
    Texture fallback(*this, gpu::SampledTexture::Type::Image2D);
    constexpr std::array<std::uint8_t, 4> zero{};
    fallback.uploadRGBA8(1, 1, zero);
    dummy = fallback.image;
    return dummy && rootFor(1);
}

Root Context::rootFor(UINT samplerMask)
{
    // Preserve sparse WGSL registers while keeping each table within the tier-1 sampler budget.
    if (auto it = roots.find(samplerMask); it != roots.end())
        return it->second;
    D3D12_DESCRIPTOR_RANGE textures{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, TextureCount, 0, 0, 0 };
    D3D12_DESCRIPTOR_RANGE ranges[SamplerCount]{};
    UINT count = 0;
    for (UINT mask = samplerMask; mask; mask &= mask - 1)
    {
        if (count == SamplerCount)
            return {};
        ranges[count] = { D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, UINT(std::countr_zero(mask)) + 1, 0, count };
        ++count;
    }
    D3D12_ROOT_PARAMETER params[SamplerRoot + 1]{};
    for (UINT i = 0; i < UniformSlots.size(); ++i)
    {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[i].Descriptor.ShaderRegister = UniformSlots[i];
    }
    params[ScaleRoot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[ScaleRoot].Constants = { 33, 0, 4 };
    params[SpecializationRoot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[SpecializationRoot].Descriptor.ShaderRegister = 34;
    params[TextureRoot].DescriptorTable = { 1, &textures };
    params[SamplerRoot].DescriptorTable = { count, ranges };
    D3D12_ROOT_SIGNATURE_DESC signature{ SamplerRoot + 1, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ComPtr<ID3DBlob> blob;
    Root root;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))))
        return {};
    roots.emplace(samplerMask, root);
    return root;
}

Context::~Context()
{
    if (!pending.empty() && serial)
        fence->SetEventOnCompletion(serial, nullptr);
}

std::unique_ptr<Commands> Context::acquire()
{
    // Reclaim before the next frame's uploads, not after they have already
    // had to replace buffers still referenced by the completed list.
    if (pending.empty())
        return std::make_unique<Commands>(*this);
    auto oldest = pending.front()->serial;
    if (fence->GetCompletedValue() < oldest)
    {
        if (pending.size() < MaxPending)
            return std::make_unique<Commands>(*this);
        if (FAILED(fence->SetEventOnCompletion(oldest, nullptr)))
            return nullptr;
    }
    auto cmd = std::move(pending.front());
    pending.pop_front();
    cmd->buffers.clear();
    cmd->retained.clear();
    if (FAILED(cmd->allocator->Reset()) || FAILED(cmd->list->Reset(cmd->allocator.Get(), nullptr)))
        cmd->list.Reset();
    return cmd;
}

bool Context::submit(std::unique_ptr<Commands> cmd, bool wait)
{
    if (!cmd->list || FAILED(cmd->list->Close()))
        return false;
    ID3D12CommandList* lists[]{ cmd->list.Get() };
    handle->ExecuteCommandLists(1, lists);
    cmd->serial = serial + 1;
    pending.push_back(std::move(cmd));
    if (FAILED(handle->Signal(fence.Get(), serial + 1)))
        return false;
    ++serial;
    if (wait || pending.size() > MaxPending)
    {
        if (FAILED(fence->SetEventOnCompletion(wait ? serial : pending.front()->serial, nullptr)))
            return false;
        if (wait)
            pending.clear();
        else
            pending.pop_front();
    }
    return fence->GetCompletedValue() != UINT64_MAX;
}

Heap Context::heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, bool visible)
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{ type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE :
                                                            D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    Heap result;
    device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result));
    return result;
}

Resource Context::buffer(UINT64 size, D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    D3D12_RESOURCE_DESC desc{ D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN,
                              { 1, 0 }, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE };
    auto state = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST;
    Resource result;
    device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&result));
    return result;
}

void Buffer::allocate(std::size_t size)
{
    if (type() == Type::Index && storage->size != size)
    {
        indices.reset();
        max16.clear();
        max32.clear();
        if (size && size <= UINT_MAX)
        {
            indices.reset(new (std::nothrow) std::byte[size]{});
            if (!indices)
            {
                storage = std::make_shared<Storage>();
                return;
            }
        }
    }
    if (storage.use_count() == 1 && storage->size == size)
        return;
    for (auto& old : previous)
    {
        if (old.use_count() == 1 && old->size == size)
        {
            storage.swap(old);
            return;
        }
    }
    previous[1] = std::move(previous[0]);
    previous[0] = std::move(storage);
    storage = std::make_shared<Storage>();
    if (!size || size > UINT_MAX)
        return;
    storage->handle = queue.buffer(size, D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RANGE empty{};
    void* mapped{};
    if (storage->handle && SUCCEEDED(storage->handle->Map(0, &empty, &mapped)))
    {
        storage->bytes = static_cast<std::byte*>(mapped);
        storage->size = UINT(size);
    }
}

void Buffer::setData(std::span<const std::byte> data, Usage)
{
    allocate(data.size());
    writtenEnd = storage->size;
    if (storage->bytes)
    {
        std::memcpy(storage->bytes, data.data(), data.size());
        if (indices)
        {
            std::memcpy(indices.get(), data.data(), data.size());
            max16.clear();
            max32.clear();
        }
    }
}

void Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    auto size = storage->size;
    if (data.empty())
        return;
    if (offset > size || data.size() > size - offset)
    {
        storage = std::make_shared<Storage>();
        writtenEnd = 0;
        return;
    }
    auto end = offset + data.size();
    // Appends are safe, but an earlier draw may still reference overwritten bytes.
    if (storage.use_count() > 1 && offset < storage->readEnd)
    {
        auto old = storage;
        allocate(size);
        if (!storage->bytes)
            return;
        // Upload memory can be write-combined. Avoid reading unused capacity.
        if (offset)
            std::memcpy(storage->bytes, old->bytes, std::min(offset, writtenEnd));
        if (end < writtenEnd)
            std::memcpy(storage->bytes + end, old->bytes + end, writtenEnd - end);
    }
    std::memcpy(storage->bytes + offset, data.data(), data.size());
    if (indices)
    {
        std::memcpy(indices.get() + offset, data.data(), data.size());
        for (auto* cache : { &max16, &max32 })
            if (!cache->empty())
                std::fill(cache->begin() + offset / BlockSize, cache->begin() + (end - 1) / BlockSize + 1, UINT_MAX);
    }
    writtenEnd = std::max(writtenEnd, end);
}

UINT Buffer::lastIndex(std::size_t offset, UINT bytes, std::size_t width) const
{
    // Repeated terrain and mesh draws can reuse full-block maxima without reading upload memory.
    auto& cache = width == 2 ? max16 : max32;
    const auto end = offset + bytes;
    UINT last = 0;
    while (offset < end)
    {
        const auto length = std::min(end - offset, BlockSize - offset % BlockSize);
        UINT* cached = nullptr;
        if (length == BlockSize)
        {
            if (cache.empty())
                cache.resize((storage->size - 1) / BlockSize + 1, UINT_MAX);
            cached = &cache[offset / BlockSize];
        }
        if (!cached || *cached == UINT_MAX)
        {
            UINT maximum = 0;
            for (auto i = offset; i < offset + length; i += width)
            {
                UINT index{};
                std::memcpy(&index, indices.get() + i, width);
                maximum = std::max(maximum, index);
            }
            if (cached)
                *cached = maximum;
            last = std::max(last, maximum);
        }
        else
            last = std::max(last, *cached);
        offset += length;
    }
    return last;
}

std::vector<char> loadShader(const std::string& name)
{
    std::ifstream file("shaders/" + name + ".dxil", std::ios::binary);
    return { std::istreambuf_iterator<char>(file), {} };
}

namespace
{
class Device final : public gpu::Device, private gpu::TargetOperations
{
public:
    Context queue;

private:
    gpu::TargetOperations& targets() override { return *this; }
    bool requiresExplicitPasses() const noexcept override { return true; }
    int maxTextureSize() const noexcept override { return 16384; }
    bool supportsBlockAlignedBC() const noexcept override { return true; }
    unsigned int maxSamples() const noexcept override { return queue.maxSamples; }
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
        if (!native || &native->queue != &queue)
            return false;
        commands.release();
        return queue.submit(std::unique_ptr<Commands>(native));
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
        if (!static_cast<Buffer&>(*buffer).storage->bytes)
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
            case S::AddressMode::Wrap: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            case S::AddressMode::Mirror: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
            case S::AddressMode::BorderClamp: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
            default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            }
        };
        auto sampler = std::make_unique<Sampler>(queue);
        auto& info = sampler->desc;
        info.AddressU = info.AddressW = address(desc.wrapS);
        info.AddressV = address(desc.wrapT);
        info.MaxAnisotropy = std::clamp(desc.anisotropy, 1, 16);
        info.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        info.MaxLOD = desc.mipFilter == S::MipFilter::None ? 0.0f : D3D12_FLOAT32_MAX;
        info.Filter = info.MaxAnisotropy > 1 ? D3D12_FILTER_ANISOTROPIC :
            D3D12_ENCODE_BASIC_FILTER(desc.minFilter == S::Filter::Linear, desc.magFilter == S::Filter::Linear,
                                      desc.mipFilter == S::MipFilter::Linear, D3D12_FILTER_REDUCTION_TYPE_STANDARD);
        return sampler;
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
        if (src.vertex.empty() || src.fragment.empty() || features.preferTextureGather ||
            src.uniformBlocks.size() > 1 || !src.outputs.empty() || !src.attributes.empty() ||
            (!src.specialization.empty() && src.specialization.size() != 16) ||
            (src.depthTexture.slot.specified() && src.depthTexture.slot.index() >= TextureCount) ||
            (src.compareDepth && (!src.depthTexture.slot.specified() || features.multisampleDepth)) ||
            (src.dataTexture.slot.specified() && src.dataTexture.slot.index() >= TextureCount))
            return nullptr;
        auto program = std::make_unique<Program>(queue);
        for (auto pairs : { src.textureSamplers, src.fallbackSamplers })
        {
            for (const auto& pair : pairs)
            {
                if (pair.texture.index() >= TextureCount || !pair.sampler || pair.sampler > 32)
                    return nullptr;
                program->samplerMask |= 1u << (pair.sampler - 1);
            }
        }
        program->comparison = src.compareDepth;
        program->multisampleDepth = features.multisampleDepth;
        program->sceneLight = src.sceneLight;
        if (!src.specialization.empty())
        {
            auto& values = program->specialization;
            values = queue.buffer(UniformAlignment, D3D12_HEAP_TYPE_UPLOAD);
            D3D12_RANGE empty{};
            void* mapped{};
            if (!values || FAILED(values->Map(0, &empty, &mapped)))
                return nullptr;
            std::memcpy(mapped, src.specialization.data(), src.specialization.size_bytes());
            values->Unmap(0, nullptr);
        }
        program->fallback.assign(src.fallbackSamplers.begin(), src.fallbackSamplers.end());
        program->fallbackData = src.fallbackData;
        program->data = src.dataTexture.slot;
        if (program->fallbackData && !program->data.specified())
            program->data = 15;
        if (src.compareDepth)
            program->samplerMask |= 1u << src.depthTexture.slot.index();
        program->root = queue.rootFor(program->samplerMask ? program->samplerMask : 1u);
        if (!program->root)
            return nullptr;
        program->vertex = loadShader(std::string(src.vertex) + "_vs");
        program->fragment = loadShader(std::string(src.fragment) + "_fs");
        if (program->vertex.empty() || program->fragment.empty())
            return nullptr;
        program->pairs.assign(src.textureSamplers.begin(), src.textureSamplers.end());
        program->depth = src.depthTexture.slot;
        if (!src.uniformBlocks.empty())
        {
            const auto& block = src.uniformBlocks.front();
            auto slot = std::find(UniformSlots.begin(), UniformSlots.end(), block.slot);
            if (slot == UniformSlots.end() || !block.size || block.size > D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
                return nullptr;
            program->uniformRoot = UINT(slot - UniformSlots.begin());
            program->uniformSize = block.size;
        }
        return program;
    }
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor& desc) override
    {
        auto* shader = dynamic_cast<const Program*>(&desc.program);
        using F = gpu::RenderTarget::ColorFormat;
        using D = gpu::RenderTarget::DepthFormat;
        bool metered = desc.target.meter != F::None;
        if (!shader || &shader->queue != &queue ||
            (desc.target.samples != 1 && (desc.target.samples != 4 || maxSamples() < 4)) ||
            (metered && (!supportsMetering() || desc.target.color != F::RGBA16F || desc.target.meter != F::RGBA16F)) ||
            (desc.target.maskMeter && !metered) ||
            (desc.target.depth == D::None && (desc.target.color == F::None || desc.state.depthTest || desc.state.depthMask)) ||
            (desc.stencil != gpu::StencilMode::Disabled && desc.target.depth != D::Depth24Stencil8))
            return nullptr;
        auto pipeline = std::make_unique<Pipeline>(desc, *shader);
        if (metered && pipeline->handle && !pipeline->metered)
        {
            if (!shader->comparison)
                queue.meterFailed = true;
            return nullptr;
        }
        return pipeline->handle ? std::move(pipeline) : nullptr;
    }
    gpu::RenderTarget* renderTarget(std::uintptr_t value) const override { return reinterpret_cast<Target*>(value); }
    bool bind(std::uintptr_t, bool) override { return false; }
    bool beginPass(std::uintptr_t, const gpu::PassLoad&) override { return false; }
    bool supportsMetering() const override { return !queue.meterFailed; }
    void setMetering(bool) override {}
    void setMeterWrites(bool enabled) override { queue.meterWrites = enabled; }
    void setViewport(int, int, int, int) override {}
    std::array<float, 2> depthRange() const override { return { 0, 1 }; }
    void setDepthRange(float, float) override {}
    void clearAttachments(gpu::Attachment, const std::array<float, 4>&) override {}
    void setVertexConstant(unsigned int, float, float, float, float) override {}
    void setVertexConstant(unsigned int, const Color&) override {}
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format format, int width, int height,
        gpu::Sampler sampler, std::span<const gpu::DataTexture::Region> initial) override
    {
        if (width <= 0 || height <= 0 || width > maxTextureSize() || height > maxTextureSize())
            return nullptr;
        auto texture = std::make_unique<DataTexture>(queue, format, width, height);
        if (!texture->image)
            return nullptr;
        if (format != gpu::DataTexture::Format::RGBA32F)
            texture->sampler = createSampler(sampler);
        for (const auto& region : initial)
            texture->update(region);
        return texture->image ? std::move(texture) : nullptr;
    }
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override { return createReadback(queue); }
    void releaseFrameReadback() override { queue.frameReadback.Reset(); }
    bool readRGBA8(const gpu::RenderTarget& source, int x, int y, int width, int height, std::byte* pixels) override
    {
        auto* target = dynamic_cast<const Target*>(&source);
        return target && &target->queue == &queue && readRegion(*target, x, y, width, height, pixels);
    }
};
} // namespace

std::unique_ptr<gpu::Device> createDevice()
{
    auto device = std::make_unique<Device>();
    return device->queue.initialize() ? std::move(device) : nullptr;
}

} // namespace celestia::d3d12
