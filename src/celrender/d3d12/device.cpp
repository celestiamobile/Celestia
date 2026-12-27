// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <fstream>
#include <iterator>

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

    // WGSL group zero maps directly to b0..3, t0..5 and s1..6 in register space zero.
    D3D12_DESCRIPTOR_RANGE ranges[]{
        { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, TextureCount, 0, 0, 0 },
        { D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, SamplerCount, 1, 0, 0 },
    };
    D3D12_ROOT_PARAMETER params[UniformCount + 2]{};
    for (UINT i = 0; i < UniformCount; ++i)
    {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[i].Descriptor.ShaderRegister = i;
    }
    params[UniformCount].DescriptorTable = { 1, &ranges[0] };
    params[UniformCount + 1].DescriptorTable = { 1, &ranges[1] };
    D3D12_ROOT_SIGNATURE_DESC signature{ UniformCount + 2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ComPtr<ID3DBlob> blob;
    return SUCCEEDED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) &&
           SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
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
        std::memcpy(storage->bytes, data.data(), data.size());
}

void Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    auto size = storage->size;
    if (offset > size || data.size() > size - offset || data.empty())
        return;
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
    writtenEnd = std::max(writtenEnd, end);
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
        if (src.vertex.empty() || src.fragment.empty() || features.multisampleDepth || features.preferTextureGather ||
            src.uniformBlocks.size() > 1 || src.textureSamplers.size() > 3 ||
            (src.depthTexture.slot.specified() && src.depthTexture.slot.index() >= TextureCount))
            return nullptr;
        for (const auto& pair : src.textureSamplers)
            if (pair.texture.index() >= TextureCount || !pair.sampler || pair.sampler > SamplerCount)
                return nullptr;
        auto program = std::make_unique<Program>(queue);
        program->vertex = loadShader(std::string(src.vertex) + "_vs");
        program->fragment = loadShader(std::string(src.fragment) + "_fs");
        if (program->vertex.empty() || program->fragment.empty())
            return nullptr;
        program->pairs.assign(src.textureSamplers.begin(), src.textureSamplers.end());
        program->depth = src.depthTexture.slot;
        if (!src.uniformBlocks.empty())
        {
            const auto& block = src.uniformBlocks.front();
            if (block.slot >= UniformCount || !block.size || block.size > D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
                return nullptr;
            program->uniform = block.slot;
            program->uniformSize = block.size;
        }
        return program;
    }
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor& desc) override
    {
        auto* shader = dynamic_cast<const Program*>(&desc.program);
        using F = gpu::RenderTarget::ColorFormat;
        if (!shader || &shader->queue != &queue || desc.target.samples != 1 || desc.target.meter != F::None ||
            (desc.target.color != F::RGBA8 && desc.target.color != F::RGBA16F))
            return nullptr;
        auto pipeline = std::make_unique<Pipeline>(desc, *shader);
        return pipeline->handle ? std::move(pipeline) : nullptr;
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
    auto device = std::make_unique<Device>();
    return device->queue.initialize() ? std::move(device) : nullptr;
}

} // namespace celestia::d3d12
