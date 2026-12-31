// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "device.h"

#include <map>

namespace celestia::webgpu
{

bool endErrorScope(const wgpu::Instance&, const wgpu::Device&);
std::string readShader(const char*);

struct MipmapCache
{
    wgpu::ShaderModule shader;
    wgpu::Sampler sampler;
    std::map<wgpu::TextureFormat, wgpu::RenderPipeline> pipelines;
    wgpu::ComputePipeline volumePipeline;
};

struct DataTexture final : gpu::DataTexture
{
    void bind(gpu::TextureSlot) const override {}
    void update(const Region&) override;

    wgpu::Device owner;
    wgpu::Texture texture;
    wgpu::TextureView view;
    std::unique_ptr<gpu::SamplerState> sampler;
};

struct SampledTexture final : gpu::SampledTexture
{
    SampledTexture(const wgpu::Instance& instance, const wgpu::Device& device, Type type, unsigned int limit,
                   const std::shared_ptr<MipmapCache>& cache) :
        instance(instance), owner(device), maxSize(limit), kind(type), mipmaps(cache) {}

    Type type() const override { return kind; }
    bool isSampleable() const override { return view != nullptr; }
    void bind(gpu::TextureSlot) const override {}
    void setBorderColor(Color) override;
    void upload(const engine::Image&, Mipmaps, int) override;
    void generateMipmaps() override;
    void uploadRGBA8(int, int, std::span<const std::uint8_t>) override;
    void updateR8(int, int, int, int, std::span<const std::uint8_t>) override;
    void uploadR8Volume(int, int, int, std::span<const std::uint8_t>) override;
    void uploadRGBA16F(int, int, int, std::span<const std::byte>) override;

    wgpu::Instance instance;
    wgpu::Device owner;
    unsigned int maxSize;
    wgpu::Texture texture;
    wgpu::TextureView view;
    struct Version {};
    std::shared_ptr<Version> version;

private:
    Type kind;
    std::shared_ptr<MipmapCache> mipmaps;
    bool prepareMipmaps(wgpu::RenderPipeline&);
    void generateVolumeMipmaps();
    void reset()
    {
        version.reset();
        view = nullptr;
        texture = nullptr;
    }
    bool allocate(unsigned int, unsigned int, unsigned int, wgpu::TextureFormat, bool, unsigned int depth = 1);
    void write(unsigned int, const void*, std::size_t, bool compressed = false);
};

struct Buffer final : gpu::Buffer
{
    Buffer(const wgpu::Instance& instance, const wgpu::Device& device, Type type, std::uint64_t limit) :
        gpu::Buffer(type), instance(instance), owner(device), maxSize(limit) {}
    void allocate(std::size_t);
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t, std::span<const std::byte>) override;

    wgpu::Instance instance;
    wgpu::Device owner;
    wgpu::Buffer handle;
    bool storage{};
    std::unique_ptr<std::byte[]> indexData;
    using Ranges = std::map<std::size_t, std::size_t>;
    mutable std::vector<std::weak_ptr<Ranges>> pending;
    static constexpr std::size_t BlockSize = 256;
    struct IndexBounds
    {
        std::uint32_t first{ UINT32_MAX };
        std::uint32_t last{};
    };
    mutable std::vector<IndexBounds> bounds16, bounds32;
    const std::uint64_t maxSize;
    std::size_t size{};
};

struct MeterState
{
    static constexpr unsigned int Binding = 33;
    wgpu::Buffer scale;
    bool enabled{};
    bool writes{ true };
    bool failed{};
};

struct Sampler final : gpu::SamplerState
{
    bool isValid() const override { return handle != nullptr; }
    wgpu::Device owner;
    wgpu::Sampler handle;
};

struct Target final : gpu::RenderTarget
{
    Target(unsigned int width, unsigned int height, bool hdr, int samples = 1) :
        gpu::RenderTarget(width, height, samples, hdr)
    {}
    Layout layout() const override;
    bool isValid() const override { return attachments == Attachment::Depth ? depth != nullptr : texture && view; }
    bool isMultisample() const override { return samples() > 1; }
    gpu::TargetBinding binding() const override { return destination; }
    bool hasMeter() const override { return meter != nullptr; }
    bool hasMultisampleDepth() const override { return isMultisample() && sampledDepth; }

    // No implicit pass or texture unit exists on WebGPU.
    bool beginPass(const gpu::PassLoad&) const override { return false; }
    bool endPass(const gpu::PassStore&) override { return false; }
    bool resolve(Attachment) override { return false; }
    void bindColor(gpu::TextureSlot) const override {}
    void bindDepth(gpu::TextureSlot) const override {}
    void bindShadowMap(gpu::TextureSlot) const override {}
    void bindMultisampleDepth(gpu::TextureSlot) const override {}
    void bindMeter(gpu::TextureSlot) const override {}
    void bindForReadback() const override {}

    gpu::TargetBinding destination;
    Attachment attachments{ Attachment::Color };
    DepthFormat depthFormat{ DepthFormat::None };
    wgpu::Texture texture;
    wgpu::TextureView view;
    wgpu::TextureView meter;
    wgpu::TextureView multisampleColor;
    bool bgra{ false };
    bool clearOnFirstPass{ false };
    wgpu::TextureView multisampleMeter;
    wgpu::Texture depthTexture;
    wgpu::TextureView depth;
    wgpu::TextureView sampledDepth;
};

struct Program final : gpu::ShaderProgram
{
    struct RejectedPipeline : gpu::RenderPipeline
    {
        RejectedPipeline(const gpu::PipelineDescriptor& desc, bool meterOnly) :
            gpu::RenderPipeline(desc), depthBias(desc.depthBias), stencil(desc.stencil),
            overwriteDepth(desc.overwriteDepth), meterOnly(meterOnly) {}

        bool matches(const gpu::PipelineDescriptor& desc) const
        {
            // The ordinary native pipeline is shared by plain and metered layouts.
            return target.color == desc.target.color && target.depth == desc.target.depth && target.samples == desc.target.samples &&
                   state == desc.state && colorBlend == desc.colorBlend && transparentBackground == desc.transparentBackground &&
                   cullBackFaces == desc.cullBackFaces && clockwise == desc.clockwise &&
                   depthBias == desc.depthBias && depthOnlySlopeBias == desc.depthOnlySlopeBias &&
                   stencil == desc.stencil && overwriteDepth == desc.overwriteDepth &&
                   accepts(desc.vertices);
        }

        int depthBias;
        gpu::StencilMode stencil;
        bool overwriteDepth;
        bool meterOnly;
    };
    mutable std::vector<std::unique_ptr<RejectedPipeline>> rejected;
    bool sceneLight{};
    wgpu::Device owner;
    wgpu::ShaderModule vertex;
    wgpu::ShaderModule fragment;
    wgpu::BindGroupLayout bindings;
    wgpu::PipelineLayout layout;
    struct Pair
    {
        unsigned int texture;
        unsigned int sampler;
        bool volume;
    };
    std::vector<Pair> pairs;
    gpu::TextureSlot depth;
    bool multisampleDepth{};
    wgpu::Sampler comparison;
    gpu::TextureSlot data;
    unsigned int uniform{};
    std::size_t uniformSize{};

    // WGSL uses explicit bindings only; no legacy parameter is valid.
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

// Validated pipeline attributes are float vectors or packed unorm8 colors.
inline std::size_t attributeWidth(const gpu::VertexObject::AttributeFormat& attr)
{
    using Type = gpu::VertexObject::DataType;
    if (attr.type == Type::Short || attr.type == Type::UnsignedShort)
        return attr.components * sizeof(std::uint16_t);
    return attr.components * (attr.type == Type::Float ? sizeof(float) : 1u);
}

struct Pipeline final : gpu::RenderPipeline
{
    Pipeline(const gpu::PipelineDescriptor& desc, const Program& shader) :
        gpu::RenderPipeline(desc), shader(shader) {}
    const Program& shader;
    wgpu::RenderPipeline handle;
    wgpu::RenderPipeline metered;
};

struct Commands final : gpu::CommandBuffer
{
    void recordRead(const Buffer&, std::size_t begin, std::size_t end);
    std::map<WGPUBuffer, std::shared_ptr<Buffer::Ranges>> reads;
    std::vector<std::shared_ptr<SampledTexture::Version>> textures;
    wgpu::Device owner;
    wgpu::CommandBuffer preparation;
    wgpu::CommandBuffer handle;
};

std::unique_ptr<gpu::ComputePipeline> createComputePipeline(const wgpu::Instance&, const wgpu::Device&,
                                                            const wgpu::Limits&, const gpu::ComputePipelineDescriptor&,
                                                            gpu::TargetOperations&);
bool dispatchCompute(const wgpu::Device&, const wgpu::CommandEncoder&, Commands&,
                     const gpu::ComputePipeline&, const gpu::ComputeDispatch&);

std::unique_ptr<gpu::CommandEncoder> createEncoder(gpu::Device&, const wgpu::Device&, bool, MeterState&);

} // namespace celestia::webgpu
