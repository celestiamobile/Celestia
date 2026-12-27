// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::vulkan
{

void barrier(vk::CommandBuffer cmd)
{
    using P = vk::PipelineStageFlagBits;
    using A = vk::AccessFlagBits;
    vk::MemoryBarrier memory(A::eMemoryWrite, A::eMemoryRead | A::eMemoryWrite);
    cmd.pipelineBarrier(P::eAllCommands, P::eAllCommands, {}, memory, {}, {});
}

Commands::Commands(Context& c) : ctx(c), cmd(c.begin()) {}

vk::DescriptorSet Commands::allocate(vk::DescriptorSetLayout layout)
{
    if (!remaining)
    {
        using D = vk::DescriptorType;
        constexpr unsigned int count = 128;
        constexpr vk::DescriptorPoolSize sizes[]{
            { D::eUniformBuffer, count }, { D::eSampledImage, count * 3 }, { D::eSampler, count * 2 },
        };
        pools.push_back(ctx.device->createDescriptorPoolUnique({ {}, count, sizes }));
        remaining = count;
    }
    --remaining;
    return ctx.device->allocateDescriptorSets({ *pools.back(), layout }).front();
}

namespace
{
class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    explicit Encoder(Context& c) : commands(std::make_unique<Commands>(c)), cmd(*commands->cmd) {}

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& desc) override
    {
        using A = gpu::Attachment;
        auto* native = dynamic_cast<Target*>(&desc.target);
        if (!commands || target || !native || &native->color->ctx != &commands->ctx ||
            desc.store.resolve != A::None || (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        target = native;
        auto attachment = [&](const std::shared_ptr<Image>& image, A bit)
        {
            commands->images.push_back(image);
            vk::RenderingAttachmentInfo info(*image->view, vk::ImageLayout::eGeneral);
            info.loadOp = util::is_set(desc.load.clear, bit) ? vk::AttachmentLoadOp::eClear :
                          util::is_set(desc.load.discard, bit) ? vk::AttachmentLoadOp::eDontCare : vk::AttachmentLoadOp::eLoad;
            info.storeOp = util::is_set(desc.store.discard, bit) ? vk::AttachmentStoreOp::eDontCare : vk::AttachmentStoreOp::eStore;
            return info;
        };
        auto color = attachment(target->color, A::Color);
        color.clearValue.color = vk::ClearColorValue(desc.load.color);
        vk::RenderingInfo info({}, vk::Rect2D({}, target->color->extent), 1, 0, color);
        vk::RenderingAttachmentInfo depthAttachment;
        vk::RenderingAttachmentInfo stencil;
        if (target->depth)
        {
            depthAttachment = attachment(target->depth, A::Depth);
            depthAttachment.clearValue.depthStencil = vk::ClearDepthStencilValue(1.0f, 0);
            info.pDepthAttachment = &depthAttachment;
            if (target->depth->sampledDepth)
            {
                stencil = attachment(target->depth, A::Stencil);
                stencil.clearValue.depthStencil = vk::ClearDepthStencilValue(1.0f, 0);
                info.pStencilAttachment = &stencil;
            }
        }
        commands->ctx.beginRendering(cmd, &static_cast<const VkRenderingInfo&>(info));
        setRenderRegion(0, 0, target->width(), target->height());
        return this;
    }
    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        return target ? nullptr : std::move(commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override { return target->layout(); }
    bool trySetLineWidth(float width) override { return width <= 1.0f; }
    void setDepthRange(float nearDepth, float farDepth) override
    {
        viewport.minDepth = std::clamp(nearDepth, 0.0f, 1.0f);
        viewport.maxDepth = std::clamp(farDepth, 0.0f, 1.0f);
        cmd.setViewport(0, viewport);
    }
    bool setRenderRegion(int x, int y, int w, int h) override
    {
        if (!target || x < 0 || y < 0 || w <= 0 || h <= 0 ||
            x > static_cast<int>(target->width()) - w || y > static_cast<int>(target->height()) - h)
            return false;
        int top = static_cast<int>(target->height()) - y - h;
        viewport = vk::Viewport(x, top, w, h, 0, 1);
        cmd.setViewport(0, viewport);
        cmd.setScissor(0, vk::Rect2D({ x, top }, vk::Extent2D(w, h)));
        return true;
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!target || !native || &native->shader.ctx != &commands->ctx || p.target != target->layout())
            return false;
        pipeline = native;
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *native->handle);
        textures = {};
        depth.reset();
        uniform = nullptr;
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == target || !t->depth ||
            &t->depth->ctx != &commands->ctx)
            return false;
        depth = t->depth;
        return true;
    }
    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != target && bind(slot, &t->color, s);
    }
    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Texture*>(&source);
        return t && bind(slot, &t->image, s);
    }
    bool bind(gpu::TextureSlot slot, const std::shared_ptr<Image>* image, const gpu::SamplerState& s)
    {
        auto* sampler = dynamic_cast<const Sampler*>(&s);
        if (!pipeline || !sampler || &sampler->ctx != &commands->ctx || !*image || &(*image)->ctx != &commands->ctx)
            return false;
        const auto& pairs = pipeline->shader.pairs;
        for (std::size_t i = 0; i < pairs.size(); ++i)
        {
            if (pairs[i].texture.index() == slot.index())
            {
                textures[i] = { image, *sampler->handle };
                return true;
            }
        }
        return false;
    }
    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& b, std::size_t offset) override
    {
        auto* buffer = dynamic_cast<const Buffer*>(&b);
        if (!pipeline || !buffer || &buffer->ctx != &commands->ctx || !buffer->storage ||
            b.type() != gpu::Buffer::Type::Uniform || slot != pipeline->shader.uniform ||
            offset % commands->ctx.limits.minUniformBufferOffsetAlignment)
            return false;
        uniform = buffer;
        uniformOffset = offset;
        return true;
    }
    bool descriptors()
    {
        using D = vk::DescriptorType;
        const auto& shader = pipeline->shader;
        auto set = commands->allocate(*shader.bindings);
        std::array<vk::DescriptorImageInfo, 5> images;
        std::array<vk::WriteDescriptorSet, 6> writes;
        unsigned int count = 0;
        auto image = [&](unsigned int slot, D type, vk::ImageView view, vk::Sampler sampler)
        {
            images[count] = vk::DescriptorImageInfo(sampler, view, vk::ImageLayout::eGeneral);
            writes[count] = vk::WriteDescriptorSet(set, slot, 0, 1, type, &images[count]);
            ++count;
        };
        for (std::size_t i = 0; i < shader.pairs.size(); ++i)
        {
            const auto& binding = textures[i];
            if (!binding.image || !*binding.image)
                return false;
            commands->images.push_back(*binding.image);
            image(shader.pairs[i].texture.index(), D::eSampledImage, *(*binding.image)->view, {});
            image(shader.pairs[i].sampler, D::eSampler, {}, binding.sampler);
        }
        if (shader.depth.specified())
        {
            if (!depth)
                return false;
            commands->images.push_back(depth);
            image(shader.depth.index(), D::eSampledImage, depth->sampledDepth ? *depth->sampledDepth : *depth->view, {});
        }
        vk::DescriptorBufferInfo block;
        if (shader.uniformSize)
        {
            if (!uniform || !uniform->storage || uniformOffset > uniform->storage->size ||
                shader.uniformSize > uniform->storage->size - uniformOffset)
                return false;
            commands->buffers.push_back(uniform->storage);
            block = vk::DescriptorBufferInfo(*uniform->storage->buffer, uniformOffset, shader.uniformSize);
            writes[count++] = vk::WriteDescriptorSet(set, shader.uniform, 0, 1, D::eUniformBuffer, nullptr, &block);
        }
        shader.ctx.device->updateDescriptorSets(count, writes.data(), 0, nullptr);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *shader.layout, 0, set, {});
        return true;
    }
    bool draw(gpu::VertexObject& vertices, int instances, int first) override
    {
        auto layout = vertices.layout();
        if (!pipeline || !pipeline->accepts(layout) || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        unsigned int slot = 0;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            if (!b || &b->ctx != &commands->ctx || !b->storage || attr.offset >= b->storage->size ||
                b->type() != gpu::Buffer::Type::Vertex)
                return false;
            commands->buffers.push_back(b->storage);
            vk::DeviceSize offset = attr.offset;
            cmd.bindVertexBuffers(slot++, *b->storage->buffer, offset);
        }
        if (!descriptors())
            return false;
        if (layout.indexType)
        {
            auto* b = dynamic_cast<const Buffer*>(layout.indexBuffer);
            const bool small = *layout.indexType == gpu::VertexObject::IndexType::UnsignedShort;
            if (!b || !b->storage || &b->ctx != &commands->ctx || b->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(b->storage->size, first, vertices.count()))
                return false;
            commands->buffers.push_back(b->storage);
            cmd.bindIndexBuffer(*b->storage->buffer, layout.indexOffset, small ? vk::IndexType::eUint16 : vk::IndexType::eUint32);
            cmd.drawIndexed(vertices.count(), instances, first, 0, 0);
        }
        else
            cmd.draw(vertices.count(), instances, first, 0);
        return true;
    }
    bool end() override
    {
        if (!target)
            return false;
        commands->ctx.endRendering(cmd);
        barrier(cmd);
        target = nullptr;
        pipeline = nullptr;
        return true;
    }
    struct TextureBinding
    {
        const std::shared_ptr<Image>* image{};
        vk::Sampler sampler;
    };
    std::unique_ptr<Commands> commands;
    vk::CommandBuffer cmd;
    Target* target{};
    vk::Viewport viewport;
    const Pipeline* pipeline{};
    std::array<TextureBinding, 2> textures{};
    std::shared_ptr<Image> depth;
    const Buffer* uniform{};
    std::size_t uniformOffset{};
};
} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context& ctx)
{
    return std::make_unique<Encoder>(ctx);
}

} // namespace celestia::vulkan
