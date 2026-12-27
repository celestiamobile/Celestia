// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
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
constexpr UINT TextureCount = 6;
constexpr UINT SamplerCount = 6;
constexpr UINT UniformCount = 4;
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
    ComPtr<ID3D12RootSignature> root;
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
    void invalidateData() override { allocate(storage->size); writtenEnd = 0; }
    Context& queue;
    std::size_t writtenEnd{};
    std::shared_ptr<Storage> storage = std::make_shared<Storage>();
    std::array<std::shared_ptr<Storage>, 2> previous;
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

struct Target final : gpu::RenderTarget
{
    Target(Context&, unsigned int, unsigned int, Attachment, bool);
    Layout layout() const override { return formats; }
    bool isValid() const override { return color && rtv && (formats.depth == DepthFormat::None || (depth && dsv)); }
    bool isMultisample() const override { return false; }
    gpu::TargetBinding binding() const override { return destination; }
    bool hasMeter() const override { return false; }
    bool hasMultisampleDepth() const override { return false; }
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
    Layout formats;
    gpu::TargetBinding destination;
    Resource color;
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
    std::vector<TextureSampler> pairs;
    gpu::TextureSlot depth;
    unsigned int uniform{};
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
    void setParameter(int, std::span<const Eigen::Matrix4f>) const override {}
};

struct Pipeline final : gpu::RenderPipeline
{
    Pipeline(const gpu::PipelineDescriptor&, const Program&, DXGI_FORMAT mipFormat = DXGI_FORMAT_UNKNOWN);
    const Program& shader;
    ComPtr<ID3D12PipelineState> handle;
    D3D_PRIMITIVE_TOPOLOGY primitive;
    std::vector<UINT> strides;
};

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context&, bool);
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
