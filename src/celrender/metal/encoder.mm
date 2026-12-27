// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::metal
{
namespace
{
class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    Encoder(Queue q, bool transparentBackground) : queue(q), transparent(transparentBackground)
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
        if (!commands || pass || !native || native->queue != queue || desc.store.resolve != A::None ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        auto* info = [MTLRenderPassDescriptor renderPassDescriptor];
        auto attachment = [&](MTLRenderPassAttachmentDescriptor* dst, id<MTLTexture> image, A bit)
        {
            dst.texture = image;
            dst.loadAction = util::is_set(desc.load.clear, bit) ? MTLLoadActionClear :
                             util::is_set(desc.load.discard, bit) ? MTLLoadActionDontCare : MTLLoadActionLoad;
            dst.storeAction = util::is_set(desc.store.discard, bit) ? MTLStoreActionDontCare : MTLStoreActionStore;
        };
        const auto& c = desc.load.color;
        attachment(info.colorAttachments[0], native->color, A::Color);
        info.colorAttachments[0].clearColor = MTLClearColorMake(c[0], c[1], c[2], c[3]);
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
        [pass setFrontFacingWinding:MTLWindingCounterClockwise];
        setRenderRegion(0, 0, m_target->width(), m_target->height());
        return this;
    }

    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        return pass ? nullptr : std::move(commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override { return m_target->layout(); }
    const gpu::RenderTarget* target() const override { return m_target; }
    bool trySetLineWidth(float width) override { return width <= 1.0f; }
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
        [pass setScissorRect:MTLScissorRect{ unsigned(x), top, unsigned(w), unsigned(h) }];
        return true;
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!m_target || !native || native->shader.queue != queue || p.target != m_target->layout() ||
            p.transparentBackground != transparent)
            return false;
        pipeline = native;
        [pass setRenderPipelineState:native->handle];
        [pass setDepthStencilState:native->depth];
        [pass setCullMode:native->cull];
        textures = 0;
        hasDepth = false;
        uniform = nullptr;
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == m_target || !t->depth || t->queue != queue)
            return false;
        [pass setFragmentTexture:t->depth atIndex:pipeline->shader.depth.index()];
        hasDepth = true;
        return true;
    }
    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && t->queue == queue && bind(slot, t->color, s);
    }
    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Texture*>(&source);
        return t && t->queue == queue && bind(slot, t->image, s);
    }
    bool bind(gpu::TextureSlot slot, id<MTLTexture> image, const gpu::SamplerState& s)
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
            [pass setVertexTexture:image atIndex:slot.index()];
            [pass setFragmentTexture:image atIndex:slot.index()];
            [pass setVertexSamplerState:sampler->handle atIndex:pairs[i].sampler];
            [pass setFragmentSamplerState:sampler->handle atIndex:pairs[i].sampler];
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
    bool draw(gpu::VertexObject& vertices, int instances, int first) override
    {
        auto layout = vertices.layout();
        if (!pipeline || !vertices.created() || !pipeline->accepts(layout) || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        const auto& shader = pipeline->shader;
        if (textures != (1u << shader.pairs.size()) - 1 || shader.depth.specified() != hasDepth)
            return false;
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
                [pass setVertexBytes:bytes length:shader.uniformSize atIndex:shader.uniform];
                [pass setFragmentBytes:bytes length:shader.uniformSize atIndex:shader.uniform];
            }
            else
            {
                retain(*uniform, uniformOffset + shader.uniformSize);
                [pass setVertexBuffer:buffer offset:uniformOffset atIndex:shader.uniform];
                [pass setFragmentBuffer:buffer offset:uniformOffset atIndex:shader.uniform];
            }
        }
        unsigned int slot = FirstVertexBuffer;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            if (!b || b->queue != queue || b->type() != gpu::Buffer::Type::Vertex || attr.offset >= b->storage->handle.length)
                return false;
            auto& bound = vertexBuffers[slot - FirstVertexBuffer];
            if (bound.storage != b->storage.get() || bound.offset != attr.offset)
            {
                retain(*b, b->storage->handle.length);
                [pass setVertexBuffer:b->storage->handle offset:attr.offset atIndex:slot];
                bound = { b->storage.get(), attr.offset };
            }
            ++slot;
        }
        if (layout.indexType)
        {
            auto* b = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!b || b->queue != queue || b->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(b->storage->handle.length, first, vertices.count()))
                return false;
            auto offset = layout.indexOffset + first * layout.indexWidth();
            retain(*b, offset + vertices.count() * layout.indexWidth());
            auto type = *layout.indexType == gpu::VertexObject::IndexType::UnsignedShort ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
            [pass drawIndexedPrimitives:pipeline->primitive indexCount:vertices.count() indexType:type
                            indexBuffer:b->storage->handle indexBufferOffset:offset instanceCount:instances];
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
        m_target = nullptr;
        pipeline = nullptr;
        return true;
    }

    struct VertexBinding
    {
        const Storage* storage;
        std::size_t offset;
    };
    std::array<VertexBinding, MaxBufferSlots - FirstVertexBuffer> vertexBuffers{};
    Queue queue;
    bool transparent;
    std::unique_ptr<Commands> commands = std::make_unique<Commands>();
    id<MTLRenderCommandEncoder> pass;
    Target* m_target{};
    MTLViewport viewport{};
    const Pipeline* pipeline{};
    unsigned int textures{};
    bool hasDepth{};
    const Buffer* uniform{};
    std::size_t uniformOffset{};
};
} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(Queue queue, bool transparent)
{
    return std::make_unique<Encoder>(queue, transparent);
}

} // namespace celestia::metal
