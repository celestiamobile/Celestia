// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <bit>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

#include "device.h"
#include <celutil/color.h>

namespace celestia::d3d12
{

using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;
using Heap = ComPtr<ID3D12DescriptorHeap>;
constexpr UINT UniformAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
constexpr UINT TextureCount = 32;
constexpr UINT SamplerCount = 16;
constexpr std::array UniformSlots{ 0u, 1u, 2u, 3u, 16u };
constexpr UINT ScaleRoot = UINT(UniformSlots.size());
constexpr UINT SpecializationRoot = ScaleRoot + 1;
constexpr UINT TextureRoot = SpecializationRoot + 1;
constexpr UINT SamplerRoot = TextureRoot + 1;
using Root = ComPtr<ID3D12RootSignature>;
inline const auto Sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

struct Storage
{
    Resource handle;
    std::byte* bytes{};
    UINT size{};
    UINT readEnd{};
};

struct Context;
struct Commands final : gpu::CommandBuffer
{
    explicit Commands(Context&);
    void transition(ID3D12Resource*, D3D12_RESOURCE_STATES, D3D12_RESOURCE_STATES,
                    UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
    Context& queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    Heap views, filters;
    std::vector<ComPtr<IUnknown>> retained;
    std::vector<std::shared_ptr<Storage>> buffers;
    UINT64 serial{};
};

struct Context
{
    ~Context();
    bool initialize();
    std::unique_ptr<Commands> acquire();
    bool submit(std::unique_ptr<Commands>, bool wait = false);
    Resource buffer(UINT64, D3D12_HEAP_TYPE);
    Heap heap(D3D12_DESCRIPTOR_HEAP_TYPE, UINT count = 1, bool visible = false);
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> handle;
    Root rootFor(UINT samplerMask);
    std::map<UINT, Root> roots;
    Resource dummy, frameReadback;
    UINT maxSamples{ 1 };
    bool meterWrites{ true };
    bool meterFailed{};
    ComPtr<ID3D12Fence> fence;
    UINT64 serial{};
    std::deque<std::unique_ptr<Commands>> pending;
    std::map<DXGI_FORMAT, ComPtr<ID3D12PipelineState>> mipPipelines;
};

struct Buffer final : gpu::Buffer
{
    Buffer(Context& q, Type t) : gpu::Buffer(t), queue(q) {}
    void allocate(std::size_t);
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t, std::span<const std::byte>) override;
    Context& queue;
    std::size_t writtenEnd{};
    std::shared_ptr<Storage> storage = std::make_shared<Storage>();
    std::array<std::shared_ptr<Storage>, 2> previous;
    std::unique_ptr<std::byte[]> indices;
    UINT lastIndex(std::size_t offset, UINT bytes, std::size_t width) const;
    static constexpr UINT BlockSize = 256;
    mutable std::vector<UINT> max16, max32;
};

struct Texture final : gpu::SampledTexture
{
    Texture(Context& q, Type type) : kind(type), queue(q) {}
    Type type() const override { return kind; }
    bool isSampleable() const override { return image != nullptr; }
    void bind(gpu::TextureSlot) const override {}
    void setBorderColor(Color) override {}
    void upload(const engine::Image&, Mipmaps, int) override;
    void generateMipmaps() override;
    void uploadRGBA8(int, int, std::span<const std::uint8_t>) override;
    void updateR8(int, int, int, int, std::span<const std::uint8_t>) override;
    void uploadR8Volume(int, int, int, std::span<const std::uint8_t>) override;
    void uploadRGBA16F(int, int, int, std::span<const std::byte>) override;
    Type kind;
    Context& queue;
    Resource image;
};

struct DataTexture final : gpu::DataTexture
{
    DataTexture(Context&, Format, UINT, UINT);
    void bind(gpu::TextureSlot) const override {}
    void update(const Region&) override;
    Context& queue;
    Resource image;
    std::unique_ptr<gpu::SamplerState> sampler;
};

struct Target final : gpu::RenderTarget
{
    Target(Context&, unsigned int, unsigned int, Attachment, int, bool);
    Layout layout() const override { return formats; }
    bool isValid() const override;
    bool isMultisample() const override { return samples() > 1; }
    gpu::TargetBinding binding() const override { return destination; }
    bool hasMeter() const override { return meter != nullptr; }
    bool hasMultisampleDepth() const override { return isMultisample() && depth; }
    bool beginPass(const gpu::PassLoad&) const override { return false; }
    bool endPass(const gpu::PassStore&) override { return false; }
    bool resolve(Attachment) override { return false; }
    void bindColor(gpu::TextureSlot) const override {}
    void bindDepth(gpu::TextureSlot) const override {}
    void bindShadowMap(gpu::TextureSlot) const override {}
    void bindMultisampleDepth(gpu::TextureSlot) const override {}
    void bindMeter(gpu::TextureSlot) const override {}
    void bindForReadback() const override {}
    Context& queue;
    Attachment attachments;
    Layout formats;
    gpu::TargetBinding destination;
    Resource color, meter, multisampleColor, multisampleMeter;
    Heap rtv, dsv;
    Resource depth;
};

struct Sampler final : gpu::SamplerState
{
    Context& queue;
    D3D12_SAMPLER_DESC desc{};
    explicit Sampler(Context& q) : queue(q) {}
};

struct Program final : gpu::ShaderProgram
{
    Context& queue;
    explicit Program(Context& q) : queue(q) {}
    std::vector<char> vertex, fragment;
    std::vector<TextureSampler> pairs, fallback;
    gpu::TextureSlot depth, data;
    bool multisampleDepth{}, comparison{}, sceneLight{}, fallbackData{};
    Resource specialization;
    UINT samplerMask{};
    Root root;
    UINT samplerIndex(UINT reg) const
    {
        return std::popcount(samplerMask & ((1u << (reg - 1)) - 1));
    }
    UINT uniformRoot{};
    std::size_t uniformSize{};

    int parameterSlot(const char*) const override { return -1; }
    int attribIndex(const char*) const override { return -1; }
    void use() const override {}
    void setTextureBinding(gpu::TextureBinding) const override {}
    void setParameter(int, float) const override {}
    void setParameter(int, int) const override {}
    void setParameter(int, const Eigen::Vector2f&) const override {}
    void setParameter(int, const Eigen::Vector3f&) const override {}
    void setParameter(int, const Eigen::Vector4f&) const override {}
    void setParameter(int, const Eigen::Matrix3f&) const override {}
    void setParameter(int, const Eigen::Matrix4f&) const override {}
    void setParameter(int, std::span<const int>) const override {}
    void setParameter(int, std::span<const Eigen::Vector3f>) const override {}
    void setParameter(int, std::span<const Eigen::Vector4f>) const override {}
    void setParameter(int, std::span<const Eigen::Matrix4f>) const override {}
};

struct Pipeline final : gpu::RenderPipeline
{
    Pipeline(const gpu::PipelineDescriptor&, const Program&, DXGI_FORMAT mipFormat = DXGI_FORMAT_UNKNOWN);
    const Program& shader;
    ComPtr<ID3D12PipelineState> handle, metered;
    D3D_PRIMITIVE_TOPOLOGY primitive;
    std::vector<UINT> strides, widths;
};

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context&, bool);
std::unique_ptr<gpu::PixelReadback> createReadback(Context&);
bool readRegion(const Target&, int, int, int, int, std::byte*);
std::vector<char> loadShader(const std::string&);
struct Bindings
{
    std::array<Resource, TextureCount> images;
    std::array<D3D12_SAMPLER_DESC, SamplerCount> samplers{};
    bool apply(Commands&, UINT mip = 0, UINT levels = UINT(-1));
    UINT used{};
};
DXGI_FORMAT colorFormat(gpu::RenderTarget::ColorFormat);
DXGI_FORMAT depthFormat(gpu::RenderTarget::DepthFormat);

} // namespace celestia::d3d12
