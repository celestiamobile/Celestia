// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::d3d12
{
Commands::Commands(Context& q) : queue(q)
{
    if (SUCCEEDED(q.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
        q.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
}

void Commands::transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to, UINT index)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = { resource, index, from, to };
    list->ResourceBarrier(1, &barrier);
}

bool Bindings::apply(Commands& cmd, UINT mip, UINT levels)
{
    // Each recorded table is immutable until its command list retires.
    constexpr UINT tables = 128;
    auto& q = cmd.queue;
    auto& views = cmd.views;
    auto& filters = cmd.filters;
    if (used == tables)
    {
        cmd.retained.push_back(std::move(views));
        cmd.retained.push_back(std::move(filters));
        used = 0;
    }
    if (!views || !filters)
    {
        views = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, TextureCount * tables, true);
        filters = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, SamplerCount * tables, true);
        if (!views || !filters)
            return false;
    }
    if (used == 0)
    {
        ID3D12DescriptorHeap* heaps[]{ views.Get(), filters.Get() };
        cmd.list->SetDescriptorHeaps(2, heaps);
    }
    auto table = [&](ID3D12DescriptorHeap* heap, UINT slot, UINT count, auto write)
    {
        auto stride = q.device->GetDescriptorHandleIncrementSize(heap->GetDesc().Type);
        auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
        auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr += used * count * stride;
        gpu.ptr += used * count * stride;
        for (UINT i = 0; i < count; ++i)
        {
            write(i, cpu);
            cpu.ptr += stride;
        }
        cmd.list->SetGraphicsRootDescriptorTable(slot, gpu);
    };
    table(views.Get(), UniformCount, TextureCount, [&](UINT i, D3D12_CPU_DESCRIPTOR_HANDLE dst)
    {
        const auto& image = images[i];
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = image ? image->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM;
        if (srv.Format == DXGI_FORMAT_R32_TYPELESS)
            srv.Format = DXGI_FORMAT_R32_FLOAT;
        else if (srv.Format == DXGI_FORMAT_R24G8_TYPELESS)
            srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (image && image->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
        {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            srv.Texture3D = { mip, levels, 0 };
        }
        else
        {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D = { mip, image ? levels : 1, 0, 0 };
        }
        q.device->CreateShaderResourceView(image.Get(), &srv, dst);
        if (image)
            cmd.retained.push_back(image);
    });
    table(filters.Get(), UniformCount + 1, SamplerCount, [&](UINT i, D3D12_CPU_DESCRIPTOR_HANDLE dst)
    {
        auto& sampler = samplers[i];
        if (!sampler.AddressU)
        {
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.MaxAnisotropy = 1;
        }
        q.device->CreateSampler(&sampler, dst);
    });
    ++used;
    return true;
}

namespace
{
class Encoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    Encoder(Context& q, bool alpha) : queue(q), transparent(alpha), commands(q.acquire()) {}

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& desc) override
    {
        using A = gpu::Attachment;
        auto* t = dynamic_cast<Target*>(&desc.target);
        if (!commands || !commands->list || m_target || !t || &t->queue != &queue || desc.store.resolve != A::None ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        m_target = t;
        auto* list = commands->list.Get();
        list->SetGraphicsRootSignature(queue.root.Get());
        auto rtv = t->rtv->GetCPUDescriptorHandleForHeapStart();
        commands->retained.push_back(t->color);
        commands->transition(t->color.Get(), Sampled, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (util::is_set(desc.load.clear, A::Color))
            list->ClearRenderTargetView(rtv, desc.load.color.data(), 0, nullptr);
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        if (t->depth)
        {
            commands->retained.push_back(t->depth);
            commands->transition(t->depth.Get(), Sampled, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            dsv = t->dsv->GetCPUDescriptorHandleForHeapStart();
            D3D12_CLEAR_FLAGS flags{};
            if (util::is_set(desc.load.clear, A::Depth))
                flags |= D3D12_CLEAR_FLAG_DEPTH;
            if (util::is_set(desc.load.clear, A::Stencil) && t->formats.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
                flags |= D3D12_CLEAR_FLAG_STENCIL;
            if (flags)
                list->ClearDepthStencilView(dsv, flags, 1, 0, 0, nullptr);
        }
        list->OMSetRenderTargets(1, &rtv, FALSE, t->depth ? &dsv : nullptr);
        setRenderRegion(0, 0, t->width(), t->height());
        return this;
    }

    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        return m_target ? nullptr : std::move(commands);
    }

private:
    gpu::RenderTarget::Layout targetLayout() const override { return m_target->layout(); }
    const gpu::RenderTarget* target() const override { return m_target; }
    bool trySetLineWidth(float width) override { return width <= 1.0f; }
    void setDepthRange(float nearDepth, float farDepth) override
    {
        viewport.MinDepth = std::clamp(nearDepth, 0.0f, 1.0f);
        viewport.MaxDepth = std::clamp(farDepth, 0.0f, 1.0f);
        commands->list->RSSetViewports(1, &viewport);
    }
    bool setRenderRegion(int x, int y, int w, int h) override
    {
        if (!m_target || x < 0 || y < 0 || w <= 0 || h <= 0 ||
            x > int(m_target->width()) - w || y > int(m_target->height()) - h)
            return false;
        int top = int(m_target->height()) - y - h;
        viewport = { float(x), float(top), float(w), float(h), 0, 1 };
        D3D12_RECT rect{ x, top, x + w, top + h };
        commands->list->RSSetViewports(1, &viewport);
        commands->list->RSSetScissorRects(1, &rect);
        return true;
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!m_target || !native || &native->shader.queue != &queue || p.target != m_target->layout() ||
            p.transparentBackground != transparent)
            return false;
        pipeline = native;
        commands->retained.push_back(native->handle);
        commands->list->SetPipelineState(native->handle.Get());
        commands->list->IASetPrimitiveTopology(native->primitive);
        bindings.images = {};
        uniform = nullptr;
        dirty = true;
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == m_target || !t->depth || &t->queue != &queue)
            return false;
        bindings.images[pipeline->shader.depth.index()] = t->depth;
        dirty = true;
        return true;
    }
    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && &t->queue == &queue && bind(slot, t->color, s);
    }
    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Texture*>(&source);
        return t && &t->queue == &queue && bind(slot, t->image, s);
    }
    bool bind(gpu::TextureSlot slot, const Resource& image, const gpu::SamplerState& s)
    {
        auto* sampler = dynamic_cast<const Sampler*>(&s);
        if (!pipeline || !sampler || &sampler->queue != &queue || !image)
            return false;
        for (const auto& pair : pipeline->shader.pairs)
        {
            if (pair.texture.index() != slot.index())
                continue;
            if (pair.volume != (image->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D))
                return false;
            bindings.images[slot.index()] = image;
            bindings.samplers[pair.sampler - 1] = sampler->desc;
            dirty = true;
            return true;
        }
        return false;
    }
    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& b, std::size_t offset) override
    {
        auto* buffer = dynamic_cast<const Buffer*>(&b);
        if (!pipeline || !buffer || &buffer->queue != &queue || b.type() != gpu::Buffer::Type::Uniform ||
            !pipeline->shader.uniformSize || slot != pipeline->shader.uniform || offset % UniformAlignment ||
            offset > buffer->storage->size || pipeline->shader.uniformSize > buffer->storage->size - offset)
            return false;
        uniform = buffer;
        uniformOffset = UINT(offset);
        return true;
    }
    D3D12_GPU_VIRTUAL_ADDRESS retain(const Buffer& b, UINT end)
    {
        const auto& storage = b.storage;
        storage->readEnd = storage.use_count() == 1 ? end : std::max(storage->readEnd, end);
        commands->buffers.push_back(storage);
        return storage->handle->GetGPUVirtualAddress();
    }
    bool draw(gpu::VertexObject& vertices, int instances, int first) override
    {
        auto layout = vertices.layout();
        if (!pipeline || !vertices.created() || !pipeline->accepts(layout) || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        auto* list = commands->list.Get();
        const auto& shader = pipeline->shader;
        if (dirty)
        {
            for (const auto& pair : shader.pairs)
                if (!bindings.images[pair.texture.index()])
                    return false;
            if (shader.depth.specified() && !bindings.images[shader.depth.index()])
                return false;
            if ((!shader.pairs.empty() || shader.depth.specified()) && !bindings.apply(*commands))
                return false;
            dirty = false;
        }
        if (shader.uniformSize)
        {
            if (!uniform || uniformOffset > uniform->storage->size || shader.uniformSize > uniform->storage->size - uniformOffset)
                return false;
            auto address = retain(*uniform, uniformOffset + UINT(shader.uniformSize));
            list->SetGraphicsRootConstantBufferView(shader.uniform, address + uniformOffset);
        }
        D3D12_VERTEX_BUFFER_VIEW views[32];
        UINT slot = 0;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            if (!b || &b->queue != &queue || b->type() != gpu::Buffer::Type::Vertex || attr.offset >= b->storage->size)
                return false;
            auto size = b->storage->size;
            views[slot] = { retain(*b, size) + attr.offset, size - UINT(attr.offset), pipeline->strides[slot] };
            ++slot;
        }
        list->IASetVertexBuffers(0, slot, views);
        if (layout.indexType)
        {
            auto* b = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!b || &b->queue != &queue || b->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(b->storage->size, first, vertices.count()))
                return false;
            auto offset = layout.indexOffset + first * layout.indexWidth();
            auto size = UINT(vertices.count() * layout.indexWidth());
            D3D12_INDEX_BUFFER_VIEW view{ retain(*b, UINT(offset) + size) + offset, size,
                                          layout.indexWidth() == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT };
            list->IASetIndexBuffer(&view);
            list->DrawIndexedInstanced(vertices.count(), instances, 0, 0, 0);
        }
        else
            list->DrawInstanced(vertices.count(), instances, first, 0);
        return true;
    }
    bool end() override
    {
        if (!m_target)
            return false;
        commands->transition(m_target->color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, Sampled);
        if (m_target->depth)
            commands->transition(m_target->depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, Sampled);
        m_target = nullptr;
        pipeline = nullptr;
        return true;
    }

    Context& queue;
    bool transparent;
    std::unique_ptr<Commands> commands;
    Target* m_target{};
    D3D12_VIEWPORT viewport{};
    const Pipeline* pipeline{};
    Bindings bindings;
    bool dirty{};
    const Buffer* uniform{};
    UINT uniformOffset{};
};
} // namespace

std::unique_ptr<gpu::CommandEncoder> createEncoder(Context& queue, bool transparent)
{
    return std::make_unique<Encoder>(queue, transparent);
}

} // namespace celestia::d3d12
