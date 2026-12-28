// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>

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

void Commands::recordRead(const std::shared_ptr<Storage>& storage, std::size_t begin, std::size_t end)
{
    auto& ranges = reads[storage];
    if (!ranges)
    {
        ranges = std::make_shared<Storage::Ranges>();
        std::erase_if(storage->pending, [](const auto& pending) { return pending.expired(); });
        storage->pending.emplace_back(ranges);
    }
    // Merge adjacent reads, so streaming into unused space need not rename the buffer.
    auto it = ranges->upper_bound(begin);
    if (it != ranges->begin() && std::prev(it)->second >= begin)
        --it;
    while (it != ranges->end() && it->first <= end)
    {
        begin = std::min(begin, it->first);
        end = std::max(end, it->second);
        it = ranges->erase(it);
    }
    ranges->emplace_hint(it, begin, end);
}

vk::DescriptorSet Commands::allocate(vk::DescriptorSetLayout layout)
{
    if (!remaining)
    {
        using D = vk::DescriptorType;
        constexpr unsigned int count = 128;
        constexpr vk::DescriptorPoolSize sizes[]{
            { D::eUniformBuffer, count * 3 }, { D::eSampledImage, count * Program::MaxImages },
            { D::eSampler, count * Program::MaxImages },
        };
        pools.push_back(ctx.device->createDescriptorPoolUnique({ {}, count, sizes }));
        remaining = count;
    }
    --remaining;
    return ctx.device->allocateDescriptorSets({ *pools.back(), layout }).front();
}

namespace
{
template<typename Index>
Storage::IndexBounds indexBounds(Storage& storage, std::size_t begin, std::size_t end)
{
    auto& cache = sizeof(Index) == 2 ? storage.bounds16 : storage.bounds32;
    constexpr auto block = Storage::BlockSize;
    Storage::IndexBounds result;
    while (begin < end)
    {
        const auto size = std::min(end - begin, block - begin % block);
        Storage::IndexBounds partial;
        if (size == block && cache.empty())
            cache.resize((storage.size - 1) / block + 1);
        auto& bounds = size == block ? cache[begin / block] : partial;
        if (bounds.first > bounds.last)
        {
            for (auto i = begin; i < begin + size; i += sizeof(Index))
            {
                Index value;
                std::memcpy(&value, storage.data + i, sizeof(value));
                bounds.first = std::min<std::uint32_t>(bounds.first, value);
                bounds.last = std::max<std::uint32_t>(bounds.last, value);
            }
        }
        result.first = std::min(result.first, bounds.first);
        result.last = std::max(result.last, bounds.last);
        begin += size;
    }
    return result;
}

class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    Encoder(Context& c, bool transparent) :
        commands(std::make_unique<Commands>(c)), cmd(*commands->cmd), transparentBackground(transparent) {}

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& desc) override
    {
        using A = gpu::Attachment;
        auto* native = dynamic_cast<Target*>(&desc.target);
        if (!commands || m_target || !native || &native->ctx != &commands->ctx ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        const auto load = desc.load.clear | desc.load.discard;
        const auto resolve = desc.store.resolve;
        const auto resolvable = native->isMultisample() ? A::Color | (load & A::Meter) : A::None;
        if (((load | desc.store.discard) & ~native->attachments) != A::None ||
            (resolve & (desc.store.discard | ~resolvable)) != A::None)
            return nullptr;
        const auto discard = desc.store.discard | (desc.store.preserveResolvedColor ? resolve & ~A::Color : resolve);
        m_target = native;
        meterActive = util::is_set(load, A::Meter);
        scale = meterActive ? desc.load.physicalLightScale : 1.0f;
        scaleBuffer.reset();
        auto attachment = [&](const std::shared_ptr<Image>& image, A bit)
        {
            commands->images.push_back(image);
            vk::RenderingAttachmentInfo info(*image->view, vk::ImageLayout::eGeneral);
            info.loadOp = util::is_set(load, bit) ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
            info.storeOp = util::is_set(discard, bit) ? vk::AttachmentStoreOp::eDontCare : vk::AttachmentStoreOp::eStore;
            return info;
        };
        auto colorAttachment = [&](const auto& image, const auto& multisample, A bit)
        {
            auto color = attachment(multisample ? multisample : image, bit);
            if (util::is_set(resolve, bit))
            {
                commands->images.push_back(image);
                color.resolveMode = vk::ResolveModeFlagBits::eAverage;
                color.resolveImageView = *image->view;
                color.resolveImageLayout = vk::ImageLayout::eGeneral;
            }
            return color;
        };
        vk::RenderingInfo info;
        info.renderArea.extent = vk::Extent2D(native->width(), native->height());
        info.layerCount = 1;
        vk::RenderingAttachmentInfo colors[2];
        if (native->color)
        {
            colors[0] = colorAttachment(native->color, native->multisampleColor, A::Color);
            colors[0].clearValue.color = vk::ClearColorValue(desc.load.color);
            if (meterActive)
            {
                colors[1] = colorAttachment(native->meter, native->multisampleMeter, A::Meter);
                colors[1].clearValue.color = vk::ClearColorValue(std::array<float, 4>{});
            }
            info.colorAttachmentCount = meterActive ? 2 : 1;
            info.pColorAttachments = colors;
        }
        vk::RenderingAttachmentInfo depthAttachment;
        vk::RenderingAttachmentInfo stencil;
        if (m_target->depth)
        {
            depthAttachment = attachment(m_target->depth, A::Depth);
            depthAttachment.clearValue.depthStencil = vk::ClearDepthStencilValue(1.0f, 0);
            info.pDepthAttachment = &depthAttachment;
            if (m_target->depth->sampledDepth)
            {
                stencil = attachment(m_target->depth, A::Stencil);
                stencil.clearValue.depthStencil = vk::ClearDepthStencilValue(1.0f, 0);
                info.pStencilAttachment = &stencil;
            }
        }
        commands->ctx.beginRendering(cmd, &static_cast<const VkRenderingInfo&>(info));
        setRenderRegion(0, 0, m_target->width(), m_target->height());
        setStencilReference(0);
        return this;
    }
    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        return m_target ? nullptr : std::move(commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override
    {
        auto layout = m_target->layout();
        layout.maskMeter = m_target->hasMeter() && !commands->ctx.meterWrites;
        return layout;
    }
    const gpu::RenderTarget* target() const override { return m_target; }
    bool trySetLineWidth(float width) override { return width <= 1.0f; }
    void setStencilReference(unsigned int value) override
    {
        cmd.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, value);
    }
    void setDepthRange(float nearDepth, float farDepth) override
    {
        viewport.minDepth = std::clamp(nearDepth, 0.0f, 1.0f);
        viewport.maxDepth = std::clamp(farDepth, 0.0f, 1.0f);
        cmd.setViewport(0, viewport);
    }
    bool setRenderRegion(int x, int y, int w, int h) override
    {
        if (!m_target || x < 0 || y < 0 || w <= 0 || h <= 0 ||
            x > static_cast<int>(m_target->width()) - w || y > static_cast<int>(m_target->height()) - h)
            return false;
        int top = static_cast<int>(m_target->height()) - y - h;
        viewport = vk::Viewport(x, top, w, h, 0, 1);
        cmd.setViewport(0, viewport);
        setScissor(x, y, w, h);
        return true;
    }
    void setScissor(int x, int y, int w, int h) override
    {
        const int width = static_cast<int>(m_target->width());
        const int height = static_cast<int>(m_target->height());
        const int left = std::clamp(x, 0, width);
        const int bottom = std::clamp(y, 0, height);
        const int right = std::clamp<std::int64_t>(std::int64_t(x) + w, left, width);
        const int top = std::clamp<std::int64_t>(std::int64_t(y) + h, bottom, height);
        cmd.setScissor(0, vk::Rect2D({ left, height - top }, vk::Extent2D(right - left, top - bottom)));
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!m_target || !native || &native->shader.ctx != &commands->ctx || p.target != targetLayout() ||
            p.transparentBackground != transparentBackground || (meterActive && !native->metered))
            return false;
        pipeline = native;
        auto& handle = commands->pipelines.emplace_back(meterActive ? native->metered : native->handle);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, **handle);
        textures.assign(native->shader.pairs.size(), TextureBinding{});
        depth.reset();
        data = native->shader.fallbackData ? commands->ctx.dummy : nullptr;
        uniform = nullptr;
        if (native->shader.sceneLight && !scaleBuffer)
        {
            scaleBuffer = std::make_shared<Storage>(commands->ctx, sizeof(scale), vk::BufferUsageFlagBits::eUniformBuffer);
            std::memcpy(scaleBuffer->data, &scale, sizeof(scale));
        }
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == m_target || !t->depth ||
            t->isMultisample() != pipeline->shader.multisampleDepth || &t->ctx != &commands->ctx)
            return false;
        depth = t->depth;
        return true;
    }
    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && bind(slot, &t->color, s);
    }
    bool setMeterTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && bind(slot, &t->meter, s);
    }
    bool setDataTexture(const gpu::DataTexture& source) override
    {
        auto* texture = dynamic_cast<const DataTexture*>(&source);
        if (!pipeline || !pipeline->shader.data.specified() || pipeline->shader.fallbackData ||
            !texture || &texture->image->ctx != &commands->ctx)
            return false;
        data = texture->image;
        return true;
    }
    bool setDataTexture(gpu::TextureSlot slot, const gpu::DataTexture& source) override
    {
        auto* texture = dynamic_cast<const DataTexture*>(&source);
        return texture && texture->sampler && bind(slot, &texture->image, *texture->sampler);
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
            if (pairs[i].texture.index() == slot.index() && pairs[i].volume == (*image)->volume)
            {
                textures[i] = { image, sampler->handle };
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
            !pipeline->shader.uniformSize || offset > buffer->storage->size ||
            pipeline->shader.uniformSize > buffer->storage->size - offset ||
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
        std::array<vk::DescriptorImageInfo, 2 * Program::MaxImages> images;
        std::array<vk::DescriptorBufferInfo, 3> blocks;
        std::array<vk::WriteDescriptorSet, 2 * Program::MaxImages + 3> writes;
        unsigned int count = 0;
        auto image = [&](unsigned int slot, const std::shared_ptr<Image>& texture)
        {
            commands->images.push_back(texture);
            auto view = texture->sampledDepth ? *texture->sampledDepth : *texture->view;
            images[count] = vk::DescriptorImageInfo({}, view, vk::ImageLayout::eGeneral);
            writes[count] = vk::WriteDescriptorSet(set, slot, 0, 1, D::eSampledImage, &images[count]);
            ++count;
        };
        auto sampler = [&](unsigned int slot, const SamplerHandle& handle)
        {
            commands->samplers.push_back(handle);
            images[count].sampler = **handle;
            writes[count] = vk::WriteDescriptorSet(set, slot, 0, 1, D::eSampler, &images[count]);
            ++count;
        };
        for (std::size_t i = 0; i < shader.pairs.size(); ++i)
        {
            const auto& binding = textures[i];
            if (!binding.image || !*binding.image)
                return false;
            image(shader.pairs[i].texture.index(), *binding.image);
            sampler(shader.pairs[i].sampler, binding.sampler);
        }
        for (const auto& pair : shader.fallbackPairs)
        {
            image(pair.texture.index(), shader.ctx.dummy);
            sampler(pair.sampler, shader.ctx.dummySampler);
        }
        if (shader.depth.specified())
        {
            if (!depth)
                return false;
            image(shader.depth.index(), depth);
            if (shader.compareDepth)
                sampler(shader.depth.index() + 1, shader.ctx.comparison);
        }
        if (shader.data.specified())
        {
            if (!data)
                return false;
            image(shader.data.index(), data);
        }
        unsigned int blockCount = 0;
        auto buffer = [&](unsigned int slot, const Storage& storage, std::size_t offset, std::size_t size)
        {
            auto& block = blocks[blockCount++];
            block = vk::DescriptorBufferInfo(*storage.buffer, offset, size);
            writes[count++] = vk::WriteDescriptorSet(set, slot, 0, 1, D::eUniformBuffer, nullptr, &block);
        };
        if (shader.sceneLight)
        {
            commands->buffers.push_back(scaleBuffer);
            buffer(Program::ScaleBinding, *scaleBuffer, 0, scaleBuffer->size);
        }
        if (shader.specialization)
        {
            commands->buffers.push_back(shader.specialization);
            buffer(Program::SpecializationBinding, *shader.specialization, 0, shader.specialization->size);
        }
        if (shader.uniformSize)
        {
            if (!uniform || !uniform->storage || uniformOffset > uniform->storage->size ||
                shader.uniformSize > uniform->storage->size - uniformOffset)
                return false;
            commands->recordRead(uniform->storage, uniformOffset, uniformOffset + shader.uniformSize);
            buffer(shader.uniform, *uniform->storage, uniformOffset, shader.uniformSize);
        }
        shader.ctx.device->updateDescriptorSets(count, writes.data(), 0, nullptr);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *shader.layout, 0, set, {});
        return true;
    }
    bool draw(gpu::VertexObject& vertices, int instances, int first, unsigned int firstInstance) override
    {
        auto layout = vertices.layout();
        if (!pipeline || !vertices.created() || !pipeline->accepts(layout) || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        const auto count = static_cast<unsigned int>(vertices.count());
        const Buffer* indices = nullptr;
        const bool small = layout.indexType == gpu::VertexObject::IndexType::UnsignedShort;
        Storage::IndexBounds range{ unsigned(first), unsigned(first) + count - 1 };
        if (layout.indexType)
        {
            indices = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!indices || !indices->storage || &indices->ctx != &commands->ctx || indices->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(indices->storage->size, first, count))
                return false;
            const auto begin = layout.indexOffset + first * layout.indexWidth();
            const auto end = begin + count * layout.indexWidth();
            range = small ? indexBounds<std::uint16_t>(*indices->storage, begin, end)
                          : indexBounds<std::uint32_t>(*indices->storage, begin, end);
            commands->recordRead(indices->storage, begin, end);
        }
        unsigned int slot = 0;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            const auto width = pipeline->widths[slot];
            const auto stride = attr.stride ? static_cast<std::size_t>(attr.stride) : width;
            const auto start = attr.perInstance ? firstInstance : range.first;
            const auto last = attr.perInstance ? std::uint64_t(firstInstance) + instances - 1 : range.last;
            if (!b || &b->ctx != &commands->ctx || !b->storage || b->type() != gpu::Buffer::Type::Vertex ||
                attr.offset % 4 || attr.offset > b->storage->size || width > b->storage->size - attr.offset ||
                last > (b->storage->size - attr.offset - width) / stride)
                return false;
            commands->recordRead(b->storage, attr.offset + start * stride, attr.offset + last * stride + width);
            // firstInstance offsets records, not the shader's instance index.
            vk::DeviceSize offset = attr.offset + (attr.perInstance ? firstInstance * stride : 0);
            cmd.bindVertexBuffers(slot++, *b->storage->buffer, offset);
        }
        if (!descriptors())
            return false;
        if (indices)
        {
            cmd.bindIndexBuffer(*indices->storage->buffer, layout.indexOffset, small ? vk::IndexType::eUint16 : vk::IndexType::eUint32);
            cmd.drawIndexed(count, instances, first, 0, 0);
        }
        else
            cmd.draw(count, instances, first, 0);
        return true;
    }
    bool end() override
    {
        if (!m_target)
            return false;
        commands->ctx.endRendering(cmd);
        barrier(cmd);
        m_target = nullptr;
        pipeline = nullptr;
        return true;
    }
    struct TextureBinding
    {
        const std::shared_ptr<Image>* image{};
        SamplerHandle sampler;
    };
    std::unique_ptr<Commands> commands;
    vk::CommandBuffer cmd;
    bool transparentBackground;
    bool meterActive{};
    float scale{};
    std::shared_ptr<Storage> scaleBuffer;
    Target* m_target{};
    vk::Viewport viewport;
    const Pipeline* pipeline{};
    std::vector<TextureBinding> textures;
    std::shared_ptr<Image> depth;
    std::shared_ptr<Image> data;
    const Buffer* uniform{};
    std::size_t uniformOffset{};
};
} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context& ctx, bool transparent)
{
    return std::make_unique<Encoder>(ctx, transparent);
}

} // namespace celestia::vulkan
