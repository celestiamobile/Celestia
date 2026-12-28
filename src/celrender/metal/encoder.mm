// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::metal
{
namespace
{
template<typename T>
std::uint32_t maxIndex(Storage& storage, std::size_t offset, std::size_t count)
{
    // Repeated indexed draws share complete blocks; only scan their partial edges.
    constexpr std::size_t block = 1024;
    if (storage.indexWidth != sizeof(T))
    {
        storage.indexWidth = sizeof(T);
        storage.indexMax.clear();
    }
    auto* indices = static_cast<const T*>(storage.handle.contents);
    std::size_t first = offset / sizeof(T);
    const auto end = first + count;
    std::uint32_t result = 0;
    while (first < end)
    {
        const auto next = std::min(end, first + block - first % block);
        if (next - first == block)
        {
            if (storage.indexMax.empty())
                storage.indexMax.resize(storage.handle.length / sizeof(T) / block, UINT32_MAX);
            auto& last = storage.indexMax[first / block];
            if (last == UINT32_MAX)
                last = *std::max_element(indices + first, indices + next);
            result = std::max(result, last);
        }
        else
            result = std::max<std::uint32_t>(result, *std::max_element(indices + first, indices + next));
        first = next;
    }
    return result;
}

class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    Encoder(Queue q, bool transparentBackground, MeterState& state) :
        queue(q), transparent(transparentBackground), meter(state)
    {
        commands->handle = [queue commandBuffer];
    }
    ~Encoder() override
    {
        if (pass)
            [pass endEncoding];
    }

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& desc) override
    {
        using A = gpu::Attachment;
        auto* native = dynamic_cast<Target*>(&desc.target);
        if (!commands || !commands->handle || pass || !native || native->queue != queue ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        const auto load = desc.load.clear | desc.load.discard;
        const auto resolve = desc.store.resolve;
        const auto resolvable = native->isMultisample() ? A::Color | (load & A::Meter) : A::None;
        if (((load | desc.store.discard) & ~native->attachments) != A::None ||
            (resolve & (desc.store.discard | ~resolvable)) != A::None)
            return nullptr;
        auto* info = [MTLRenderPassDescriptor renderPassDescriptor];
        auto attachment = [&](MTLRenderPassAttachmentDescriptor* dst, id<MTLTexture> image, A bit,
                              id<MTLTexture> multisample = nil)
        {
            dst.texture = multisample ? multisample : image;
            dst.loadAction = util::is_set(load, bit) ? MTLLoadActionClear : MTLLoadActionLoad;
            dst.storeAction = util::is_set(desc.store.discard, bit) ? MTLStoreActionDontCare : MTLStoreActionStore;
            if (util::is_set(resolve, bit))
            {
                dst.resolveTexture = image;
                dst.storeAction = bit == A::Color && desc.store.preserveResolvedColor
                    ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionMultisampleResolve;
            }
        };
        if (native->color)
        {
            const auto& c = desc.load.color;
            attachment(info.colorAttachments[0], native->color, A::Color, native->multisampleColor);
            info.colorAttachments[0].clearColor = MTLClearColorMake(c[0], c[1], c[2], c[3]);
        }
        meterActive = util::is_set(load, A::Meter);
        scale = meterActive ? desc.load.physicalLightScale : 1.0f;
        if (meterActive)
        {
            attachment(info.colorAttachments[1], native->meter, A::Meter, native->multisampleMeter);
            info.colorAttachments[1].clearColor = MTLClearColorMake(0, 0, 0, 0);
        }
        if (native->depth)
        {
            attachment(info.depthAttachment, native->depth, A::Depth);
            info.depthAttachment.clearDepth = 1.0;
            if (native->formats.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
                attachment(info.stencilAttachment, native->depth, A::Stencil);
        }
        pass = [commands->handle renderCommandEncoderWithDescriptor:info];
        if (!pass)
            return nullptr;
        m_target = native;
        setRenderRegion(0, 0, m_target->width(), m_target->height());
        return this;
    }

    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        return pass ? nullptr : std::move(commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override
    {
        auto layout = m_target->layout();
        layout.maskMeter = m_target->hasMeter() && !meter.writes;
        return layout;
    }
    const gpu::RenderTarget* target() const override { return m_target; }
    bool trySetLineWidth(float width) override { return width <= 1.0f; }
    void setStencilReference(unsigned int value) override { [pass setStencilReferenceValue:value]; }
    void setWireframe(bool enabled) override
    {
        [pass setTriangleFillMode:enabled ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    }
    void setDepthRange(float nearDepth, float farDepth) override
    {
        viewport.znear = std::clamp(nearDepth, 0.0f, 1.0f);
        viewport.zfar = std::clamp(farDepth, 0.0f, 1.0f);
        [pass setViewport:viewport];
    }
    bool setRenderRegion(int x, int y, int w, int h) override
    {
        if (!m_target || x < 0 || y < 0 || w <= 0 || h <= 0 ||
            x > static_cast<int>(m_target->width()) - w || y > static_cast<int>(m_target->height()) - h)
            return false;
        auto top = m_target->height() - y - h;
        viewport = { double(x), double(top), double(w), double(h), 0, 1 };
        [pass setViewport:viewport];
        setScissor(x, y, w, h);
        return true;
    }
    void setScissor(int x, int y, int w, int h) override
    {
        const auto left = std::max(0, x);
        const auto bottom = std::max(0, y);
        const auto right = std::min<std::int64_t>(m_target->width(), std::int64_t(x) + w);
        const auto top = std::min<std::int64_t>(m_target->height(), std::int64_t(y) + h);
        clipped = left >= right || bottom >= top;
        if (!clipped)
            [pass setScissorRect:MTLScissorRect{ unsigned(left), unsigned(m_target->height() - top),
                                                unsigned(right - left), unsigned(top - bottom) }];
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!m_target || !native || native->shader.queue != queue || p.target != targetLayout() ||
            p.transparentBackground != transparent || (meterActive && !native->metered))
            return false;
        pipeline = native;
        [pass setRenderPipelineState:meterActive ? native->metered : native->handle];
        [pass setDepthStencilState:native->depth];
        [pass setCullMode:native->cull];
        [pass setFrontFacingWinding:p.clockwise ? MTLWindingClockwise : MTLWindingCounterClockwise];
        [pass setDepthBias:native->bias slopeScale:native->slope clamp:0];
        const auto& shader = native->shader;
        if (shader.sceneLight)
            [pass setFragmentBytes:&scale length:sizeof(scale) atIndex:ScaleIndex];
        if (!shader.specialization.empty())
        {
            const auto size = shader.specialization.size() * sizeof(std::uint32_t);
            [pass setVertexBytes:shader.specialization.data() length:size atIndex:SpecializationIndex];
            [pass setFragmentBytes:shader.specialization.data() length:size atIndex:SpecializationIndex];
        }
        for (const auto& pair : shader.fallbacks)
            bindPair(pair, shader.dummy, shader.dummySampler);
        if (shader.fallbackData)
            [pass setFragmentTexture:shader.dummy atIndex:15];
        textures = 0;
        sampledTextures = {};
        hasDepth = false;
        hasData = false;
        uniform = nullptr;
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == m_target || !t->depth || t->queue != queue ||
            t->isMultisample() != pipeline->shader.multisampleDepth)
            return false;
        const auto& shader = pipeline->shader;
        [pass setFragmentTexture:t->depth atIndex:shader.depth.index()];
        if (shader.comparison)
            [pass setFragmentSamplerState:shader.comparison atIndex:samplerIndex(shader.depth.index() + 1)];
        hasDepth = true;
        return true;
    }
    bool setMeterTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && t->queue == queue && bind(slot, t->meter, s);
    }
    bool setDataTexture(const gpu::DataTexture& source) override
    {
        auto* t = dynamic_cast<const DataTexture*>(&source);
        if (!pipeline || !pipeline->shader.data.specified() || !t || t->queue != queue || !t->image)
            return false;
        [pass setFragmentTexture:t->image atIndex:pipeline->shader.data.index()];
        hasData = true;
        return true;
    }
    bool setDataTexture(gpu::TextureSlot slot, const gpu::DataTexture& source) override
    {
        auto* t = dynamic_cast<const DataTexture*>(&source);
        return t && t->queue == queue && t->sampler && bind(slot, t->image, *t->sampler);
    }
    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && t->queue == queue && bind(slot, t->color, s);
    }
    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Texture*>(&source);
        return t && t->queue == queue && bind(slot, t->image, s, t);
    }
    void bindPair(const Program::TextureSampler& pair, id<MTLTexture> image, id<MTLSamplerState> sampler)
    {
        [pass setVertexTexture:image atIndex:pair.texture.index()];
        [pass setFragmentTexture:image atIndex:pair.texture.index()];
        [pass setVertexSamplerState:sampler atIndex:samplerIndex(pair.sampler)];
        [pass setFragmentSamplerState:sampler atIndex:samplerIndex(pair.sampler)];
    }
    bool bind(gpu::TextureSlot slot, id<MTLTexture> image, const gpu::SamplerState& s, const Texture* texture = nullptr)
    {
        auto* sampler = dynamic_cast<const Sampler*>(&s);
        if (!pipeline || !sampler || sampler->queue != queue || !image)
            return false;
        const auto& pairs = pipeline->shader.pairs;
        for (std::size_t i = 0; i < pairs.size(); ++i)
        {
            if (pairs[i].texture.index() != slot.index())
                continue;
            if (pairs[i].volume != (image.textureType == MTLTextureType3D))
                return false;
            bindPair(pairs[i], image, sampler->handle);
            sampledTextures[i] = { texture, texture ? image : nil };
            textures |= 1u << i;
            return true;
        }
        return false;
    }
    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& b, std::size_t offset) override
    {
        auto* buffer = dynamic_cast<const Buffer*>(&b);
        if (!pipeline || !buffer || buffer->queue != queue || b.type() != gpu::Buffer::Type::Uniform ||
            !pipeline->shader.uniformSize || slot != pipeline->shader.uniform || offset % UniformAlignment ||
            offset > buffer->storage->handle.length || pipeline->shader.uniformSize > buffer->storage->handle.length - offset)
            return false;
        uniform = buffer;
        uniformOffset = offset;
        return true;
    }
    void retain(const Buffer& buffer, std::size_t end)
    {
        const auto& storage = buffer.storage;
        storage->readEnd = storage.use_count() == 1 ? end : std::max(storage->readEnd, end);
        commands->buffers.push_back(storage);
    }
    bool draw(gpu::VertexObject& vertices, int instances, int first, unsigned int firstInstance) override
    {
        if (!pipeline || !vertices.created() || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        auto layout = vertices.layout();
        if (!pipeline->accepts(layout))
            return false;
        const auto& shader = pipeline->shader;
        if (textures != (1u << shader.pairs.size()) - 1 || shader.depth.specified() != hasDepth ||
            shader.data.specified() != hasData)
            return false;
        // A bound streaming texture may replace its storage between draws.
        for (std::size_t i = 0; i < shader.pairs.size(); ++i)
        {
            auto& binding = sampledTextures[i];
            if (binding.texture && binding.texture->image != binding.image)
            {
                if (!binding.texture->image)
                    return false;
                binding.image = binding.texture->image;
                const auto slot = shader.pairs[i].texture.index();
                [pass setVertexTexture:binding.image atIndex:slot];
                [pass setFragmentTexture:binding.image atIndex:slot];
            }
        }
        const Buffer* indices = nullptr;
        const bool shortIndices = layout.indexType == gpu::VertexObject::IndexType::UnsignedShort;
        std::size_t lastVertex = std::size_t(first) + vertices.count() - 1;
        if (layout.indexType)
        {
            indices = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!indices || indices->queue != queue || indices->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(indices->storage->handle.length, first, vertices.count()))
                return false;
            layout.indexOffset += first * layout.indexWidth();
            lastVertex = shortIndices ? maxIndex<std::uint16_t>(*indices->storage, layout.indexOffset, vertices.count())
                                      : maxIndex<std::uint32_t>(*indices->storage, layout.indexOffset, vertices.count());
            if ((pipeline->primitive == MTLPrimitiveTypeTriangleStrip || pipeline->primitive == MTLPrimitiveTypeLineStrip) &&
                lastVertex == (shortIndices ? UINT16_MAX : UINT32_MAX))
                return false;
        }
        if (shader.uniformSize)
        {
            if (!uniform)
                return false;
            auto buffer = uniform->storage->handle;
            if (uniformOffset > buffer.length || shader.uniformSize > buffer.length - uniformOffset)
                return false;
            // Metal snapshots small blocks, so the next frame can immediately
            // reuse the upload buffer without copying the entire uniform arena.
            if (shader.uniformSize <= 4096)
            {
                auto* bytes = static_cast<const std::byte*>(buffer.contents) + uniformOffset;
                [pass setVertexBytes:bytes length:shader.uniformSize atIndex:shader.uniformIndex()];
                [pass setFragmentBytes:bytes length:shader.uniformSize atIndex:shader.uniformIndex()];
            }
            else
            {
                retain(*uniform, uniformOffset + shader.uniformSize);
                [pass setVertexBuffer:buffer offset:uniformOffset atIndex:shader.uniformIndex()];
                [pass setFragmentBuffer:buffer offset:uniformOffset atIndex:shader.uniformIndex()];
            }
        }
        unsigned int slot = FirstVertexBuffer;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            if (!b || b->queue != queue || b->type() != gpu::Buffer::Type::Vertex || attr.offset % 4)
                return false;
            const auto size = b->storage->handle.length;
            const auto width = pipeline->widths[slot - FirstVertexBuffer];
            const auto stride = attr.stride ? attr.stride : width;
            const auto last = attr.perInstance ? std::size_t(firstInstance) + instances - 1 : lastVertex;
            if (attr.offset > size || width > size - attr.offset || last > (size - attr.offset - width) / stride)
                return false;
            // Shift the records, not Metal's instance_id.
            const auto offset = attr.offset + (attr.perInstance ? firstInstance * stride : 0);
            auto& bound = vertexBuffers[slot - FirstVertexBuffer];
            const auto end = attr.offset + last * stride + width;
            if (bound.storage != b->storage.get() || bound.offset != offset)
            {
                retain(*b, end);
                [pass setVertexBuffer:b->storage->handle offset:offset atIndex:slot];
                bound = { b->storage.get(), offset };
            }
            else
                b->storage->readEnd = std::max(b->storage->readEnd, end);
            ++slot;
        }
        if (clipped)
            return true;
        if (indices)
        {
            retain(*indices, layout.indexOffset + vertices.count() * layout.indexWidth());
            auto type = shortIndices ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
            [pass drawIndexedPrimitives:pipeline->primitive indexCount:vertices.count() indexType:type
                            indexBuffer:indices->storage->handle indexBufferOffset:layout.indexOffset instanceCount:instances];
        }
        else
            [pass drawPrimitives:pipeline->primitive vertexStart:first vertexCount:vertices.count() instanceCount:instances];
        return true;
    }
    bool end() override
    {
        if (!pass)
            return false;
        [pass endEncoding];
        pass = nil;
        vertexBuffers = {};
        sampledTextures = {};
        m_target = nullptr;
        pipeline = nullptr;
        return true;
    }

    struct VertexBinding
    {
        const Storage* storage;
        std::size_t offset;
    };
    struct SampledBinding
    {
        const Texture* texture;
        id<MTLTexture> image;
    };
    std::array<VertexBinding, MaxBufferSlots - FirstVertexBuffer> vertexBuffers{};
    Queue queue;
    bool transparent;
    MeterState& meter;
    bool meterActive{};
    float scale{ 1 };
    bool clipped{};
    std::unique_ptr<Commands> commands = std::make_unique<Commands>();
    id<MTLRenderCommandEncoder> pass;
    Target* m_target{};
    MTLViewport viewport{};
    const Pipeline* pipeline{};
    unsigned int textures{};
    std::array<SampledBinding, 16> sampledTextures{};
    bool hasDepth{};
    bool hasData{};
    const Buffer* uniform{};
    std::size_t uniformOffset{};
};
} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(Queue queue, bool transparent, MeterState& meter)
{
    return std::make_unique<Encoder>(queue, transparent, meter);
}

} // namespace celestia::metal
