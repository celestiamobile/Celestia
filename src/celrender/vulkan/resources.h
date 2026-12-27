// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "device.h"

#include <vulkan/vulkan.hpp>
#include <celutil/color.h>

namespace celestia::vulkan
{

struct Context
{
    Context();
    std::uint32_t memoryType(std::uint32_t, vk::MemoryPropertyFlags) const;
    vk::UniqueCommandBuffer begin() const;
    void submit(vk::CommandBuffer) const;

    vk::UniqueInstance instance;
    vk::PhysicalDevice physical;
    vk::PhysicalDeviceLimits limits;
    vk::Format depthStencilFormat{};
    bool anisotropy{};
    vk::UniqueDevice device;
    vk::Queue queue;
    vk::UniqueCommandPool pool;
    PFN_vkCmdBeginRendering beginRendering{};
    PFN_vkCmdEndRendering endRendering{};
};

struct Storage
{
    Storage(Context&, std::size_t, vk::BufferUsageFlags);
    ~Storage();
    Context& ctx;
    vk::UniqueDeviceMemory memory;
    vk::UniqueBuffer buffer;
    std::byte* data;
    std::size_t size;
};

struct Buffer final : gpu::Buffer
{
    Buffer(Context& c, Type t) : gpu::Buffer(t), ctx(c) {}
    void allocate(std::size_t);
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t, std::span<const std::byte>) override;
    void invalidateData() override { if (storage) allocate(storage->size); }
    Context& ctx;
    std::shared_ptr<Storage> storage;
};

struct Image
{
    Image(Context&, vk::Format, vk::Extent2D, unsigned int levels, vk::ImageUsageFlags, unsigned int volumeDepth = 0);
    Context& ctx;
    vk::Format format;
    vk::Extent2D extent;
    unsigned int mipLevels;
    bool volume;
    vk::UniqueDeviceMemory memory;
    vk::UniqueImage image;
    vk::UniqueImageView view;
    vk::UniqueImageView sampledDepth;
};

struct Texture final : gpu::SampledTexture
{
    Texture(Context& c, Type type) : kind(type), ctx(c) {}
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
    Context& ctx;
    std::shared_ptr<Image> image;
};

struct Target final : gpu::RenderTarget
{
    Target(Context&, unsigned int, unsigned int, Attachment, bool);
    Layout layout() const override { return formats; }
    bool isValid() const override { return color != nullptr; }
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
    Layout formats;
    gpu::TargetBinding destination;
    std::shared_ptr<Image> color;
    std::shared_ptr<Image> depth;
};

struct Sampler final : gpu::SamplerState
{
    explicit Sampler(Context& c) : ctx(c) {}
    Context& ctx;
    vk::UniqueSampler handle;
};

struct Program final : gpu::ShaderProgram
{
    explicit Program(Context&, const Sources&);
    Context& ctx;
    vk::UniqueShaderModule vertex;
    vk::UniqueShaderModule fragment;
    vk::UniqueDescriptorSetLayout bindings;
    vk::UniquePipelineLayout layout;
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
    Pipeline(const gpu::PipelineDescriptor&, const Program&);
    const Program& shader;
    vk::UniquePipeline handle;
};

struct Commands final : gpu::CommandBuffer
{
    explicit Commands(Context&);
    Context& ctx;
    std::vector<std::shared_ptr<Storage>> buffers;
    std::vector<std::shared_ptr<Image>> images;
    std::vector<vk::UniqueDescriptorPool> pools;
    vk::UniqueCommandBuffer cmd;
    vk::DescriptorSet allocate(vk::DescriptorSetLayout);
    unsigned int remaining{};
};

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context&);
std::unique_ptr<ShaderSourceProvider> createShaderSources();
vk::Format colorFormat(gpu::RenderTarget::ColorFormat);
vk::Format depthFormat(const Context&, gpu::RenderTarget::DepthFormat);
void barrier(vk::CommandBuffer);

} // namespace celestia::vulkan
