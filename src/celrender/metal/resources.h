// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#import <Metal/Metal.h>

#include <array>

#include "device.h"
#include <celutil/color.h>

namespace celestia::metal
{

using Queue = id<MTLCommandQueue>;
constexpr std::size_t UniformAlignment = 256;

struct Storage
{
    id<MTLBuffer> handle;
    std::size_t readEnd{};
    std::vector<std::uint32_t> indexMax;
    std::size_t indexWidth{};
};

struct Buffer final : gpu::Buffer
{
    Buffer(Queue q, Type t) : gpu::Buffer(t), queue(q) {}
    void allocate(std::size_t);
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t, std::span<const std::byte>) override;
    Queue queue;
    std::shared_ptr<Storage> storage = std::make_shared<Storage>();
    std::array<std::shared_ptr<Storage>, 2> previous;
};

struct Texture final : gpu::SampledTexture
{
    Texture(Queue q, Type type) : kind(type), queue(q) {}
    Type type() const override { return kind; }
    bool isSampleable() const override { return image != nil; }
    void bind(gpu::TextureSlot) const override {}
    void setBorderColor(Color) override {}
    void upload(const engine::Image&, Mipmaps, int) override;
    void generateMipmaps() override;
    void uploadRGBA8(int, int, std::span<const std::uint8_t>) override;
    void updateR8(int, int, int, int, std::span<const std::uint8_t>) override;
    void uploadR8Volume(int, int, int, std::span<const std::uint8_t>) override;
    void uploadRGBA16F(int, int, int, std::span<const std::byte>) override;
    Type kind;
    Queue queue;
    id<MTLTexture> image;
};

struct DataTexture final : gpu::DataTexture
{
    void bind(gpu::TextureSlot) const override {}
    void update(const Region&) override;
    Queue queue;
    id<MTLTexture> image;
    std::unique_ptr<gpu::SamplerState> sampler;
};

struct Target final : gpu::RenderTarget
{
    Target(Queue, unsigned int, unsigned int, Attachment, int, bool);
    Layout layout() const override { return formats; }
    bool isValid() const override;
    bool isMultisample() const override { return samples() > 1; }
    gpu::TargetBinding binding() const override { return destination; }
    bool hasMeter() const override { return meter != nil; }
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
    Queue queue;
    Attachment attachments;
    Layout formats;
    gpu::TargetBinding destination;
    id<MTLTexture> color;
    id<MTLTexture> multisampleColor;
    id<MTLTexture> meter;
    id<MTLTexture> multisampleMeter;
    id<MTLTexture> depth;
};

struct MeterState
{
    bool writes{ true };
    bool failed{};
};

struct Sampler final : gpu::SamplerState
{
    Queue queue;
    id<MTLSamplerState> handle;
};

struct Program final : gpu::ShaderProgram
{
    Queue queue;
    id<MTLFunction> vertex;
    id<MTLFunction> fragment;
    std::vector<TextureSampler> pairs;
    std::vector<TextureSampler> fallbacks;
    id<MTLTexture> dummy;
    id<MTLSamplerState> dummySampler;
    id<MTLSamplerState> comparison;
    gpu::TextureSlot depth;
    gpu::TextureSlot data;
    bool fallbackData{};
    bool multisampleDepth{};
    bool sceneLight{};
    std::vector<std::uint32_t> specialization;
    unsigned int uniform{};
    std::size_t uniformSize{};
    unsigned int uniformIndex() const { return uniform == 16 ? 0 : uniform; }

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

// Mirror the offline binding remap. Other shader families use the low slots directly.
constexpr unsigned int samplerIndex(unsigned int binding)
{
    if (binding >= 7 && binding <= 13)
        return binding - 7;
    if (binding >= 18 && binding <= 32 && binding % 2 == 0)
        return 7 + (binding - 18) / 2;
    return binding;
}
constexpr unsigned int ScaleIndex = 6;
constexpr unsigned int SpecializationIndex = 7;
constexpr unsigned int FirstVertexBuffer = 8;
constexpr unsigned int MaxBufferSlots = 31;
struct Pipeline final : gpu::RenderPipeline
{
    Pipeline(const gpu::PipelineDescriptor&, const Program&);
    const Program& shader;
    id<MTLRenderPipelineState> handle;
    id<MTLRenderPipelineState> metered;
    id<MTLDepthStencilState> depth;
    MTLPrimitiveType primitive;
    MTLCullMode cull;
    float bias{};
    float slope{};
    std::array<std::size_t, MaxBufferSlots - FirstVertexBuffer> widths{};
};

struct Commands final : gpu::CommandBuffer
{
    id<MTLCommandBuffer> handle;
    using Buffers = std::vector<std::shared_ptr<Storage>>;
    Buffers buffers;
};

std::unique_ptr<gpu::CommandEncoder> createEncoder(Queue, bool, MeterState&);
std::unique_ptr<gpu::PixelReadback> createPixelReadback(Queue);
bool readRegion(const Target&, int, int, int, int, std::byte*);
MTLPixelFormat colorFormat(gpu::RenderTarget::ColorFormat);
MTLPixelFormat depthFormat(gpu::RenderTarget::DepthFormat);

} // namespace celestia::metal
