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
    constexpr UINT tables = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE / SamplerCount;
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
    table(views.Get(), TextureRoot, TextureCount, [&](UINT i, D3D12_CPU_DESCRIPTOR_HANDLE dst)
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
        else if (image && image->GetDesc().SampleDesc.Count > 1)
        {
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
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
    table(filters.Get(), SamplerRoot, SamplerCount, [&](UINT i, D3D12_CPU_DESCRIPTOR_HANDLE dst)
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
        if (!commands || !commands->list || m_target || !t || &t->queue != &queue ||
            (desc.load.clear & desc.load.discard) != A::None)
            return nullptr;
        const auto load = desc.load.clear | desc.load.discard;
        const auto resolvable = t->isMultisample() ? A::Color | (load & A::Meter) : A::None;
        if (((load | desc.store.discard) & ~t->attachments) != A::None ||
            (desc.store.resolve & (desc.store.discard | ~resolvable)) != A::None)
            return nullptr;
        resolve = desc.store.resolve;
        meterActive = util::is_set(load, A::Meter);
        scale = meterActive ? desc.load.physicalLightScale : 1.0f;
        m_target = t;
        auto* list = commands->list.Get();
        list->OMSetStencilRef(0);
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        if (t->color)
        {
            rtv = t->rtv->GetCPUDescriptorHandleForHeapStart();
            auto beginColor = [&](const Resource& image)
            {
                commands->retained.push_back(image);
                commands->transition(image.Get(), Sampled, D3D12_RESOURCE_STATE_RENDER_TARGET);
            };
            beginColor(t->isMultisample() ? t->multisampleColor : t->color);
            if (util::is_set(load, A::Color))
                list->ClearRenderTargetView(rtv, desc.load.color.data(), 0, nullptr);
            if (meterActive)
            {
                beginColor(t->isMultisample() ? t->multisampleMeter : t->meter);
                auto meter = rtv;
                meter.ptr += queue.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
                constexpr float zero[4]{};
                list->ClearRenderTargetView(meter, zero, 0, nullptr);
            }
        }
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        if (t->depth)
        {
            commands->retained.push_back(t->depth);
            commands->transition(t->depth.Get(), Sampled, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            dsv = t->dsv->GetCPUDescriptorHandleForHeapStart();
            D3D12_CLEAR_FLAGS flags{};
            if (util::is_set(load, A::Depth))
                flags |= D3D12_CLEAR_FLAG_DEPTH;
            if (util::is_set(load, A::Stencil))
                flags |= D3D12_CLEAR_FLAG_STENCIL;
            if (flags)
                list->ClearDepthStencilView(dsv, flags, 1, 0, 0, nullptr);
        }
        list->OMSetRenderTargets(t->color ? 1u + meterActive : 0u, t->color ? &rtv : nullptr, TRUE, t->depth ? &dsv : nullptr);
        setRenderRegion(0, 0, t->width(), t->height());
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
        layout.maskMeter = m_target->hasMeter() && !queue.meterWrites;
        return layout;
    }
    const gpu::RenderTarget* target() const override { return m_target; }
    void setStencilReference(unsigned int value) override { commands->list->OMSetStencilRef(value); }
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
        commands->list->RSSetViewports(1, &viewport);
        setScissor(x, y, w, h);
        return true;
    }
    void setScissor(int x, int y, int w, int h) override
    {
        const auto width = m_target->width(), height = m_target->height();
        auto clip = [](INT64 edge, UINT limit) { return LONG(std::clamp<INT64>(edge, 0, limit)); };
        const INT64 bottom = INT64(height) - y;
        D3D12_RECT rect{ clip(x, width), clip(bottom - std::max(0, h), height),
                         clip(INT64(x) + std::max(0, w), width), clip(bottom, height) };
        commands->list->RSSetScissorRects(1, &rect);
    }
    bool setPipeline(const gpu::RenderPipeline& p) override
    {
        auto* native = dynamic_cast<const Pipeline*>(&p);
        if (!m_target || !native || &native->shader.queue != &queue || p.target != targetLayout() ||
            p.transparentBackground != transparent || (meterActive && !native->metered))
            return false;
        pipeline = native;
        const auto& shader = native->shader;
        const auto& state = meterActive ? native->metered : native->handle;
        commands->retained.push_back(state);
        commands->list->SetGraphicsRootSignature(shader.root.Get());
        commands->list->SetPipelineState(state.Get());
        commands->list->IASetPrimitiveTopology(native->primitive);
        if (shader.sceneLight)
            commands->list->SetGraphicsRoot32BitConstant(ScaleRoot, std::bit_cast<UINT>(scale), 0);
        if (shader.specialization)
        {
            commands->retained.push_back(shader.specialization);
            commands->list->SetGraphicsRootConstantBufferView(SpecializationRoot, shader.specialization->GetGPUVirtualAddress());
        }
        bindings.images = {};
        bindings.samplers = {};
        sources = {};
        for (const auto& pair : shader.fallback)
            bindings.images[pair.texture.index()] = queue.dummy;
        if (shader.fallbackData)
            bindings.images[shader.data.index()] = queue.dummy;
        if (shader.comparison)
        {
            auto& sampler = bindings.samplers[shader.samplerIndex(shader.depth.index() + 1)];
            sampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MaxAnisotropy = 1;
        }
        uniform = nullptr;
        dirty = true;
        return true;
    }
    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (!pipeline || !pipeline->shader.depth.specified() || !t || t == m_target || !t->depth ||
            t->isMultisample() != pipeline->shader.multisampleDepth || &t->queue != &queue)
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
    bool setMeterTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        return t && t != m_target && &t->queue == &queue && bind(slot, t->meter, s);
    }
    bool setDataTexture(const gpu::DataTexture& source) override
    {
        auto* t = dynamic_cast<const DataTexture*>(&source);
        if (!pipeline || !pipeline->shader.data.specified() || !t || !t->image || &t->queue != &queue)
            return false;
        bindings.images[pipeline->shader.data.index()] = t->image;
        dirty = true;
        return true;
    }
    bool setDataTexture(gpu::TextureSlot slot, const gpu::DataTexture& source) override
    {
        auto* t = dynamic_cast<const DataTexture*>(&source);
        return t && t->sampler && &t->queue == &queue && bind(slot, t->image, *t->sampler);
    }
    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source, const gpu::SamplerState& s) override
    {
        auto* t = dynamic_cast<const Texture*>(&source);
        return t && &t->queue == &queue && bind(slot, t->image, s, t);
    }
    bool bind(gpu::TextureSlot slot, const Resource& image, const gpu::SamplerState& s, const Texture* source = nullptr)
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
            sources[slot.index()] = source;
            bindings.samplers[pipeline->shader.samplerIndex(pair.sampler)] = sampler->desc;
            dirty = true;
            return true;
        }
        return false;
    }
    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& b, std::size_t offset) override
    {
        auto* buffer = dynamic_cast<const Buffer*>(&b);
        if (!pipeline || !buffer || &buffer->queue != &queue || b.type() != gpu::Buffer::Type::Uniform ||
            !pipeline->shader.uniformSize || slot != UniformSlots[pipeline->shader.uniformRoot] || offset % UniformAlignment ||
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
    bool draw(gpu::VertexObject& vertices, int instances, int first, unsigned int firstInstance) override
    {
        if (!pipeline || !vertices.created() || instances <= 0 || first < 0 || vertices.count() <= 0)
            return false;
        auto layout = vertices.layout();
        if (!pipeline->accepts(layout))
            return false;
        auto* list = commands->list.Get();
        const auto& shader = pipeline->shader;
        for (const auto& pair : shader.pairs)
        {
            const auto slot = pair.texture.index();
            const auto* source = sources[slot];
            if (source && source->image.Get() != bindings.images[slot].Get())
            {
                bindings.images[slot] = source->image;
                dirty = true;
            }
            if (!bindings.images[slot])
                return false;
        }
        if (dirty)
        {
            if (shader.depth.specified() && !bindings.images[shader.depth.index()])
                return false;
            if (shader.data.specified() && !bindings.images[shader.data.index()])
                return false;
            if ((shader.samplerMask || shader.depth.specified() || shader.data.specified()) && !bindings.apply(*commands))
                return false;
            dirty = false;
        }
        if (shader.uniformSize)
        {
            if (!uniform || uniformOffset > uniform->storage->size || shader.uniformSize > uniform->storage->size - uniformOffset)
                return false;
            auto address = retain(*uniform, uniformOffset + UINT(shader.uniformSize));
            list->SetGraphicsRootConstantBufferView(shader.uniformRoot, address + uniformOffset);
        }
        UINT lastVertex = UINT(first) + UINT(vertices.count() - 1);
        D3D12_INDEX_BUFFER_VIEW indexView{};
        if (layout.indexType)
        {
            auto* b = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!b || &b->queue != &queue || b->type() != gpu::Buffer::Type::Index ||
                !layout.containsIndices(b->storage->size, first, vertices.count()))
                return false;
            const auto width = layout.indexWidth();
            const auto offset = layout.indexOffset + first * width;
            const auto size = UINT(vertices.count() * width);
            lastVertex = b->lastIndex(offset, size, width);
            indexView = { retain(*b, UINT(offset) + size) + offset, size,
                          width == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT };
        }
        D3D12_VERTEX_BUFFER_VIEW views[32];
        UINT slot = 0;
        for (const auto& attr : layout.attributes)
        {
            auto* b = dynamic_cast<const Buffer*>(attr.buffer.get());
            if (!b || &b->queue != &queue || b->type() != gpu::Buffer::Type::Vertex ||
                attr.offset % 4 || attr.offset >= b->storage->size)
                return false;
            const auto stride = pipeline->strides[slot];
            const auto last = attr.perInstance ? UINT64(firstInstance) + instances - 1 : lastVertex;
            const auto end = attr.offset + last * stride + pipeline->widths[slot];
            if (end > b->storage->size)
                return false;
            // firstInstance offsets records, not the shader's SV_InstanceID.
            const auto offset = UINT(attr.offset) + (attr.perInstance ? firstInstance * stride : 0u);
            views[slot] = { retain(*b, UINT(end)) + offset, b->storage->size - offset, stride };
            ++slot;
        }
        list->IASetVertexBuffers(0, slot, views);
        if (layout.indexType)
        {
            list->IASetIndexBuffer(&indexView);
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
        auto endColor = [&](const Resource& image, const Resource& msaa, gpu::Attachment attachment)
        {
            if (!util::is_set(resolve, attachment))
            {
                commands->transition(msaa ? msaa.Get() : image.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, Sampled);
                return;
            }
            commands->retained.push_back(image);
            commands->transition(msaa.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            commands->transition(image.Get(), Sampled, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            commands->list->ResolveSubresource(image.Get(), 0, msaa.Get(), 0, image->GetDesc().Format);
            commands->transition(image.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST, Sampled);
            commands->transition(msaa.Get(), D3D12_RESOURCE_STATE_RESOLVE_SOURCE, Sampled);
        };
        if (m_target->color)
            endColor(m_target->color, m_target->multisampleColor, gpu::Attachment::Color);
        if (meterActive)
            endColor(m_target->meter, m_target->multisampleMeter, gpu::Attachment::Meter);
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
    gpu::Attachment resolve{};
    bool meterActive{};
    float scale{ 1.f };
    D3D12_VIEWPORT viewport{};
    const Pipeline* pipeline{};
    Bindings bindings;
    std::array<const Texture*, TextureCount> sources{};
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
