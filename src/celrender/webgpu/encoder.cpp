// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <tuple>

namespace celestia::webgpu
{

void Commands::recordRead(const Buffer& buffer, std::size_t begin, std::size_t end)
{
    // Each recording owns its intervals until submission or abandonment.
    auto& ranges = reads[buffer.handle.Get()];
    if (!ranges)
    {
        ranges = std::make_shared<Buffer::Ranges>();
        if (buffer.pending.size() == buffer.pending.capacity())
        {
            std::erase_if(buffer.pending, [](const auto& entry) { return entry.expired(); });
            if (buffer.pending.size() > buffer.pending.capacity() / 2)
                buffer.pending.reserve(buffer.pending.size() * 2);
        }
        buffer.pending.emplace_back(ranges);
    }
    auto it = ranges->lower_bound(begin);
    if (it != ranges->begin() && std::prev(it)->second >= begin)
        --it;
    if (it != ranges->end() && it->first <= begin)
    {
        auto next = std::next(it);
        if (next == ranges->end() || next->first > end)
        {
            it->second = std::max(it->second, end);
            return;
        }
    }
    while (it != ranges->end() && it->first <= end)
    {
        begin = std::min(begin, it->first);
        end = std::max(end, it->second);
        it = ranges->erase(it);
    }
    ranges->emplace_hint(it, begin, end);
}

namespace
{

template<typename T>
Buffer::IndexBounds indexBounds(const Buffer& buffer, std::size_t offset, std::size_t count)
{
    constexpr auto block = Buffer::BlockSize;
    auto& cache = sizeof(T) == 2 ? buffer.bounds16 : buffer.bounds32;
    const auto end = offset + count * sizeof(T);
    Buffer::IndexBounds bounds;
    while (offset < end)
    {
        const auto next = std::min(end, offset + block - offset % block);
        auto scan = [&]()
        {
            Buffer::IndexBounds result;
            for (auto i = offset; i < next; i += sizeof(T))
            {
                T value;
                std::memcpy(&value, buffer.indexData.get() + i, sizeof(T));
                result.first = std::min<std::uint32_t>(result.first, value);
                result.last = std::max<std::uint32_t>(result.last, value);
            }
            return result;
        };
        Buffer::IndexBounds part;
        if (next - offset == block)
        {
            if (cache.empty())
                cache.resize((buffer.size - 1) / block + 1);
            auto& cached = cache[offset / block];
            if (cached.first > cached.last)
                cached = scan();
            part = cached;
        }
        else
        {
            part = scan();
        }
        bounds.first = std::min(bounds.first, part.first);
        bounds.last = std::max(bounds.last, part.last);
        offset = next;
    }
    return bounds;
}

class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    Encoder(gpu::Device& device, const wgpu::Device& native, bool transparent, MeterState& meter) :
        m_device(device), m_native(native), m_encoder(native.CreateCommandEncoder()), m_transparent(transparent),
        m_meter(meter) {}

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& desc) override
    {
        using A = gpu::Attachment;
        auto* target = dynamic_cast<Target*>(&desc.target);
        if (!m_encoder || m_pass || !target || !target->binding().belongsTo(m_device.targets()) ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        const auto load = desc.load.clear | desc.load.discard;
        const auto resolve = desc.store.resolve;
        const auto resolvable = target->isMultisample() ? A::Color | (load & A::Meter) : A::None;
        if (((load | desc.store.discard) & ~target->attachments) != A::None ||
            (resolve & (desc.store.discard | ~resolvable)) != A::None)
            return nullptr;
        const auto discard = desc.store.discard | (desc.store.preserveResolvedColor ? resolve & ~A::Color : resolve);
        std::array<wgpu::RenderPassColorAttachment, 2> colors{};
        auto& color = colors[0];
        color.view = target->isMultisample() ? target->multisampleColor : target->view;
        if (util::is_set(resolve, A::Color))
            color.resolveTarget = target->view;
        const bool clearColor = target->clearOnFirstPass || util::is_set(load, A::Color);
        color.loadOp = clearColor ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        color.storeOp = util::is_set(discard, A::Color) ? wgpu::StoreOp::Discard : wgpu::StoreOp::Store;
        const auto& c = desc.load.color;
        color.clearValue = { c[0], c[1], c[2], c[3] };
        wgpu::RenderPassDescriptor pass;
        if (target->view)
        {
            pass.colorAttachmentCount = 1;
            pass.colorAttachments = colors.data();
            if (util::is_set(load, A::Meter))
            {
                colors[1].view = target->isMultisample() ? target->multisampleMeter : target->meter;
                if (util::is_set(resolve, A::Meter))
                    colors[1].resolveTarget = target->meter;
                colors[1].loadOp = wgpu::LoadOp::Clear;
                colors[1].storeOp = util::is_set(discard, A::Meter) ? wgpu::StoreOp::Discard : wgpu::StoreOp::Store;
                pass.colorAttachmentCount = 2;
            }
        }
        wgpu::RenderPassDepthStencilAttachment depth;
        if (target->depth)
        {
            depth.view = target->depth;
            depth.depthLoadOp = util::is_set(load, A::Depth) ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
            depth.depthStoreOp = util::is_set(desc.store.discard, A::Depth) ? wgpu::StoreOp::Discard : wgpu::StoreOp::Store;
            depth.depthClearValue = m_device.reversedDepth() && target->view ? 0.f : 1.f;
            if (util::is_set(target->attachments, A::Stencil))
            {
                depth.stencilLoadOp = util::is_set(load, A::Stencil) ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
                depth.stencilStoreOp = util::is_set(desc.store.discard, A::Stencil) ? wgpu::StoreOp::Discard : wgpu::StoreOp::Store;
            }
            pass.depthStencilAttachment = &depth;
        }
        m_pass = m_encoder.BeginRenderPass(&pass);
        m_target = target;
        m_meterActive = pass.colorAttachmentCount == 2;
        m_writeScale = m_meterActive;
        m_scale = 1.0f;
        m_viewport = { 0, 0, target->width(), target->height() };
        return this;
    }

    bool dispatch(const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work) override
    {
        return m_encoder && !m_pass && dispatchCompute(m_native, m_encoder, *m_commands, pipeline, work);
    }

    bool prepareDraw(const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work) override
    {
        if (!m_pass)
            return false;
        if (!m_preparation)
            m_preparation = m_native.CreateCommandEncoder();
        return m_preparation && dispatchCompute(m_native, m_preparation, *m_commands, pipeline, work);
    }

    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        if (!m_encoder || m_pass)
            return nullptr;
        m_commands->owner = m_native;
        if (m_preparation)
            m_commands->preparation = m_preparation.Finish();
        m_commands->handle = m_encoder.Finish();
        m_encoder = nullptr;
        return std::move(m_commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override
    {
        auto layout = m_target->layout();
        layout.maskMeter = m_target->hasMeter() && !m_meter.writes;
        return layout;
    }
    const gpu::RenderTarget* target() const override { return m_target; }

    bool trySetLineWidth(float width) override { return width <= 1.0f; }
    void setStencilReference(unsigned int value) override { m_pass.SetStencilReference(value); }
    void setPhysicalLightScale(float scale) override { m_scale = scale; }

    void setDepthRange(float nearDepth, float farDepth) override
    {
        m_pass.SetViewport(m_viewport.x, m_viewport.y, m_viewport.width, m_viewport.height,
                           std::clamp(nearDepth, 0.0f, 1.0f), std::clamp(farDepth, 0.0f, 1.0f));
    }

    bool setRenderRegion(int x, int y, int width, int height) override
    {
        if (!m_pass || x < 0 || y < 0 || width <= 0 || height <= 0 ||
            x > static_cast<int>(m_target->width()) - width || y > static_cast<int>(m_target->height()) - height)
            return false;
        const auto top = m_target->height() - y - height;
        m_viewport = { static_cast<unsigned int>(x), top, static_cast<unsigned int>(width),
                       static_cast<unsigned int>(height) };
        setDepthRange(0.f, 1.f);
        setScissor(x, y, width, height);
        return true;
    }

    void setScissor(int x, int y, int width, int height) override
    {
        m_pass.SetScissorRect(x, m_target->height() - y - height, width, height);
    }

    bool setPipeline(const gpu::RenderPipeline& pipeline) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&pipeline);
        if (!m_pass || !native || native->shader.owner.Get() != m_native.Get() ||
            pipeline.target != targetLayout() || pipeline.transparentBackground != m_transparent ||
            (m_meterActive && !native->metered))
            return false;
        m_pipeline = native;
        m_pass.SetPipeline(m_meterActive ? native->metered : native->handle);
        m_group = nullptr;
        m_uniform = nullptr;
        m_dataChanged = false;
        m_textures.assign(native->shader.pairs.size(), nullptr);
        m_entries.clear();
        m_entries.resize(m_textures.size() * 2 + native->shader.depth.specified() +
                         native->shader.data.specified() + (native->shader.comparison != nullptr) +
                         native->shader.sceneLight + (native->shader.uniformSize != 0));
        if (native->shader.sceneLight)
        {
            if (m_writeScale)
            {
                m_native.GetQueue().WriteBuffer(m_meter.scale, 0, &m_scale, sizeof(m_scale));
                m_writeScale = false;
            }
            auto& entry = m_entries[m_entries.size() - 1 - (native->shader.uniformSize != 0)];
            entry.binding = MeterState::Binding;
            entry.buffer = m_meter.scale;
            entry.size = sizeof(float);
            m_dataChanged = true;
        }
        if (native->shader.comparison)
        {
            auto& entry = m_entries[2 * m_textures.size() + 1 + native->shader.data.specified()];
            entry.binding = native->shader.depth.index() + 1;
            entry.sampler = native->shader.comparison;
        }
        return true;
    }

    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source,
                         const gpu::SamplerState& sampler) override
    {
        auto* texture = dynamic_cast<const Target*>(&source);
        if (!m_target || !texture || !texture->texture || texture->texture.Get() == m_target->texture.Get() ||
            !(texture->texture.GetUsage() & wgpu::TextureUsage::TextureBinding) ||
            !texture->binding().belongsTo(m_device.targets()))
            return false;
        return bindTexture(slot, texture->view, sampler);
    }

    bool setMeterTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source,
                         const gpu::SamplerState& sampler) override
    {
        auto* texture = dynamic_cast<const Target*>(&source);
        return m_target && texture && texture != m_target && texture->hasMeter()
            && texture->binding().belongsTo(m_device.targets()) && bindTexture(slot, texture->meter, sampler);
    }

    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* texture = dynamic_cast<const Target*>(&source);
        if (!m_pipeline || !m_pipeline->shader.depth.specified() || !texture || texture == m_target ||
            !texture->sampledDepth || texture->isMultisample() != m_pipeline->shader.multisampleDepth ||
            !texture->binding().belongsTo(m_device.targets()))
            return false;
        auto& entry = m_entries[2 * m_textures.size()];
        entry.binding = m_pipeline->shader.depth.index();
        m_dataChanged |= entry.textureView.Get() != texture->sampledDepth.Get();
        entry.textureView = texture->sampledDepth;
        return true;
    }

    bool setDataTexture(const gpu::DataTexture& source) override
    {
        auto* texture = dynamic_cast<const DataTexture*>(&source);
        if (!m_pipeline || !m_pipeline->shader.data.specified() || !texture ||
            texture->owner.Get() != m_native.Get() || !texture->view)
            return false;
        const auto& shader = m_pipeline->shader;
        auto& entry = m_entries[2 * m_textures.size() + shader.depth.specified()];
        entry.binding = shader.data.index();
        m_dataChanged |= entry.textureView.Get() != texture->view.Get();
        entry.textureView = texture->view;
        return true;
    }

    bool setDataTexture(gpu::TextureSlot slot, const gpu::DataTexture& source) override
    {
        auto* texture = dynamic_cast<const DataTexture*>(&source);
        return texture && texture->sampler && texture->owner.Get() == m_native.Get() &&
               bindTexture(slot, texture->view, *texture->sampler);
    }

    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& sampler) override
    {
        const auto* texture = dynamic_cast<const SampledTexture*>(&source);
        return texture && texture->owner.Get() == m_native.Get() && bindTexture(slot, texture->view, sampler, texture);
    }

    bool setTexturedPipeline(const gpu::RenderPipeline& pipeline, const gpu::SampledTexture& texture,
                             const gpu::SamplerState& sampler) override
    {
        auto* state = dynamic_cast<const Sampler*>(&sampler);
        if (state && m_pipeline == &pipeline && m_textures.size() == 1 && m_textures.front() == &texture &&
            m_entries[1].sampler.Get() == state->handle.Get())
            return true;
        return gpu::RenderPassEncoder::setTexturedPipeline(pipeline, texture, sampler);
    }

    bool bindTexture(gpu::TextureSlot slot, const wgpu::TextureView& view, const gpu::SamplerState& sampler,
                     const SampledTexture* source = nullptr)
    {
        auto* state = dynamic_cast<const Sampler*>(&sampler);
        if (!m_pipeline || !slot.specified() || !view || !state || !state->handle || state->owner.Get() != m_native.Get())
            return false;
        const auto& pairs = m_pipeline->shader.pairs;
        for (std::size_t i = 0; i < pairs.size(); ++i)
        {
            if (slot.index() != pairs[i].texture)
                continue;
            using Type = gpu::SampledTexture::Type;
            if ((source ? source->type() : Type::Image2D) != (pairs[i].volume ? Type::Volume : Type::Image2D))
                return false;
            m_entries[2 * i].binding = slot.index();
            if (!source)
                m_dataChanged |= m_entries[2 * i].textureView.Get() != view.Get() ||
                                 m_entries[2 * i + 1].sampler.Get() != state->handle.Get();
            m_textures[i] = source;
            m_entries[2 * i].textureView = source ? nullptr : view;
            m_entries[2 * i + 1].binding = pairs[i].sampler;
            m_entries[2 * i + 1].sampler = state->handle;
            return true;
        }
        return false;
    }

    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& buffer, std::size_t offset) override
    {
        auto* native = dynamic_cast<const Buffer*>(&buffer);
        if (!m_pipeline || !native || native->owner.Get() != m_native.Get() || !native->handle ||
            buffer.type() != gpu::Buffer::Type::Uniform || offset > UINT32_MAX ||
            offset % m_device.uniformBufferOffsetAlignment())
            return false;
        const auto& shader = m_pipeline->shader;
        if (!shader.uniformSize || slot != shader.uniform || offset > native->size ||
            shader.uniformSize > native->size - offset)
            return false;
        auto& entry = m_entries.back();
        entry.binding = slot;
        m_uniform = native;
        m_uniformOffset = static_cast<std::uint32_t>(offset);
        entry.size = shader.uniformSize;
        return true;
    }

    bool draw(gpu::VertexObject& vertices, int instances, int first, unsigned int firstInstance) override
    {
        auto layout = vertices.layout();
        if (!m_pipeline || !vertices.created() || !m_pipeline->accepts(layout) || vertices.count() <= 0 || instances <= 0)
            return false;
        const auto& shader = m_pipeline->shader;
        if (shader.depth.specified() && !m_entries[2 * m_textures.size()].textureView)
            return false;
        if (shader.data.specified() && !m_entries[2 * m_textures.size() + shader.depth.specified()].textureView)
            return false;
        if (shader.uniformSize)
        {
            auto& entry = m_entries.back();
            if (!m_uniform || !m_uniform->handle || m_uniformOffset > m_uniform->size ||
                entry.size > m_uniform->size - m_uniformOffset)
                return false;
        }
        bool texturesChanged = false;
        for (std::size_t i = 0; i < m_textures.size(); ++i)
        {
            const auto* source = m_textures[i];
            const auto& view = m_entries[2 * i].textureView;
            if (!(source ? source->view : view))
                return false;
            texturesChanged |= source && view.Get() != source->view.Get();
        }
        if (first < 0)
            return false;
        const auto firstIndex = static_cast<std::uint32_t>(first);
        Buffer::IndexBounds verticesRead{ firstIndex, firstIndex + static_cast<std::uint32_t>(vertices.count() - 1) };
        const Buffer* indices = nullptr;
        const bool shortIndices = layout.indexType == gpu::VertexObject::IndexType::UnsignedShort;
        const auto indexWidth = layout.indexWidth();
        if (layout.indexType)
        {
            indices = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!indices || !indices->handle || !indices->indexData || indices->owner.Get() != m_native.Get() ||
                !layout.containsIndices(indices->size, firstIndex, vertices.count()))
                return false;
            layout.indexOffset += firstIndex * indexWidth;
            verticesRead = shortIndices ? indexBounds<std::uint16_t>(*indices, layout.indexOffset, vertices.count())
                                        : indexBounds<std::uint32_t>(*indices, layout.indexOffset, vertices.count());
            // WebGPU reserves the largest strip index for restart; our layout does not.
            if ((layout.primitive == gpu::VertexObject::Primitive::TriangleStrip ||
                 layout.primitive == gpu::VertexObject::Primitive::LineStrip) &&
                verticesRead.last == (shortIndices ? UINT16_MAX : UINT32_MAX))
                return false;
        }
        auto vertexRange = [instances, firstInstance, verticesRead](const auto& attr)
        {
            const auto width = attributeWidth(attr);
            const auto last = attr.perInstance ? static_cast<std::size_t>(instances - 1) + firstInstance : verticesRead.last;
            const auto stride = attr.stride ? attr.stride : width;
            return std::tuple{ width, last, stride };
        };
        for (const auto& attr : layout.attributes)
        {
            auto* buffer = dynamic_cast<const Buffer*>(attr.buffer.get());
            const auto [width, last, stride] = vertexRange(attr);
            if (!buffer || !buffer->handle || buffer->owner.Get() != m_native.Get() ||
                attr.offset % 4 || attr.offset > buffer->size || buffer->size - attr.offset < width ||
                last > (buffer->size - attr.offset - width) / stride)
                return false;
        }
        unsigned int slot = 0;
        for (const auto& attr : layout.attributes)
        {
            const auto& buffer = static_cast<const Buffer&>(*attr.buffer);
            const auto [width, last, stride] = vertexRange(attr);
            const auto firstRecord = attr.perInstance ? firstInstance : verticesRead.first;
            // Include trailing vertex padding so consecutive strips share one read interval.
            auto end = attr.offset + last * stride + width;
            if (layout.primitive == gpu::VertexObject::Primitive::LineStrip && stride > width)
                end += std::min(buffer.size - end, stride - width);
            m_commands->recordRead(buffer, attr.offset + firstRecord * stride, end);
            // Match GL's record offset without biasing the shader's instance index.
            m_pass.SetVertexBuffer(slot++, buffer.handle, attr.offset + (attr.perInstance ? firstInstance * stride : 0));
        }
        // Keep the previous group until a rebind or storage change.
        const bool rebuild = texturesChanged || m_dataChanged ||
                             (shader.uniformSize && m_entries.back().buffer.Get() != m_uniform->handle.Get());
        if (rebuild)
        {
            for (std::size_t i = 0; i < m_textures.size(); ++i)
            {
                auto& view = m_entries[2 * i].textureView;
                const auto* source = m_textures[i];
                if (!source || view.Get() == source->view.Get())
                    continue;
                view = source->view;
                if (source->version)
                    m_commands->textures.push_back(source->version);
            }
            if (shader.uniformSize)
                m_entries.back().buffer = m_uniform->handle;
            wgpu::BindGroupDescriptor group;
            group.layout = shader.bindings;
            group.entryCount = m_entries.size();
            group.entries = m_entries.data();
            m_group = m_native.CreateBindGroup(&group);
            m_dataChanged = false;
        }
        if (shader.uniformSize && (rebuild || m_boundOffset != m_uniformOffset))
        {
            // Every dynamic range must survive queue writes until submission.
            m_commands->recordRead(*m_uniform, m_uniformOffset, m_uniformOffset + shader.uniformSize);
            m_pass.SetBindGroup(0, m_group, 1, &m_uniformOffset);
            m_boundOffset = m_uniformOffset;
        }
        else if (rebuild)
        {
            m_pass.SetBindGroup(0, m_group);
        }
        if (indices)
        {
            m_commands->recordRead(*indices, layout.indexOffset, layout.indexOffset + vertices.count() * indexWidth);
            m_pass.SetIndexBuffer(indices->handle, shortIndices ? wgpu::IndexFormat::Uint16 : wgpu::IndexFormat::Uint32,
                                  layout.indexOffset);
            m_pass.DrawIndexed(vertices.count(), instances);
        }
        else
        {
            m_pass.Draw(vertices.count(), instances, firstIndex);
        }
        return true;
    }

    bool end() override
    {
        if (!m_pass)
            return false;
        m_pass.End();
        m_target->clearOnFirstPass = false;
        m_pass = nullptr;
        m_target = nullptr;
        m_pipeline = nullptr;
        m_group = nullptr;
        m_entries.clear();
        return true;
    }

    gpu::Device& m_device;
    wgpu::Device m_native;
    wgpu::CommandEncoder m_encoder;
    wgpu::CommandEncoder m_preparation;
    wgpu::RenderPassEncoder m_pass;
    bool m_transparent;
    MeterState& m_meter;
    bool m_meterActive{};
    bool m_writeScale{};
    float m_scale{};
    Target* m_target{};
    struct { unsigned int x, y, width, height; } m_viewport{};
    const Pipeline* m_pipeline{};
    wgpu::BindGroup m_group;
    const Buffer* m_uniform{};
    std::uint32_t m_uniformOffset{};
    std::uint32_t m_boundOffset{};
    bool m_dataChanged{};
    std::vector<const SampledTexture*> m_textures;
    std::vector<wgpu::BindGroupEntry> m_entries;
    std::unique_ptr<Commands> m_commands = std::make_unique<Commands>();
};

} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(gpu::Device& device, const wgpu::Device& native, bool transparent,
                                                   MeterState& meter)
{
    return std::make_unique<Encoder>(device, native, transparent, meter);
}

} // namespace celestia::webgpu
