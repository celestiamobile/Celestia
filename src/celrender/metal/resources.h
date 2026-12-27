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
};

struct Buffer final : gpu::Buffer
{
    Buffer(Queue q, Type t) : gpu::Buffer(t), queue(q) {}
    void allocate(std::size_t);
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t, std::span<const std::byte>) override;
    void invalidateData() override { allocate(storage->handle.length); }
    Queue queue;
    std::shared_ptr<Storage> storage = std::make_shared<Storage>();
    std::array<std::shared_ptr<Storage>, 2> previous;
};

struct Texture final : gpu::SampledTexture
{
    explicit Texture(Queue q) : queue(q) {}
    Type type() const override { return Type::Image2D; }
    bool isSampleable() const override { return image != nil; }
    void bind(gpu::TextureSlot) const override {}
    void setBorderColor(Color) override {}
    void upload(const engine::Image&, Mipmaps, int) override;
    void generateMipmaps() override;
    void uploadRGBA8(int, int, std::span<const std::uint8_t>) override;
    void updateR8(int, int, int, int, std::span<const std::uint8_t>) override;
    void uploadR8Volume(int, int, int, std::span<const std::uint8_t>) override { image = nil; }
    void uploadRGBA16F(int, int, int, std::span<const std::byte>) override { image = nil; }
    Queue queue;
    id<MTLTexture> image;
};

struct Target final : gpu::RenderTarget
{
    Target(Queue, unsigned int, unsigned int, Attachment, bool);
    Layout layout() const override { return formats; }
    bool isValid() const override { return color && (formats.depth == DepthFormat::None || depth); }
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
    Queue queue;
    Layout formats;
    gpu::TargetBinding destination;
    id<MTLTexture> color;
    id<MTLTexture> depth;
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

// Reserve the low Metal buffer indices for WGSL uniform bindings.
constexpr unsigned int FirstVertexBuffer = 8;
constexpr unsigned int MaxBufferSlots = 31;
struct Pipeline final : gpu::RenderPipeline
{
    Pipeline(const gpu::PipelineDescriptor&, const Program&);
    const Program& shader;
    id<MTLRenderPipelineState> handle;
    id<MTLDepthStencilState> depth;
    MTLPrimitiveType primitive;
    MTLCullMode cull;
};

struct Commands final : gpu::CommandBuffer
{
    id<MTLCommandBuffer> handle;
    using Buffers = std::vector<std::shared_ptr<Storage>>;
    Buffers buffers;
};

std::unique_ptr<gpu::CommandEncoder> createEncoder(Queue, bool);
MTLPixelFormat colorFormat(gpu::RenderTarget::ColorFormat);
MTLPixelFormat depthFormat(gpu::RenderTarget::DepthFormat);

} // namespace celestia::metal
