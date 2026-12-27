// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>

#include <celimage/image.h>
#include <celrender/capabilities.h>
#include <celrender/offscreenvolume.h>

namespace celestia::d3d12
{
DXGI_FORMAT colorFormat(gpu::RenderTarget::ColorFormat format)
{
    return format == gpu::RenderTarget::ColorFormat::RGBA16F ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
}

DXGI_FORMAT depthFormat(gpu::RenderTarget::DepthFormat format)
{
    using F = gpu::RenderTarget::DepthFormat;
    if (format == F::None)
        return DXGI_FORMAT_UNKNOWN;
    return format == F::Depth24Stencil8 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT;
}

namespace
{
Resource makeImage(Context& queue, UINT w, UINT h, DXGI_FORMAT format, UINT16 levels, D3D12_RESOURCE_FLAGS flags,
                   UINT16 volumeDepth = 0)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{ D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, w, h, 1, levels, format,
                              { 1, 0 }, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags };
    if (volumeDepth)
    {
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.DepthOrArraySize = volumeDepth;
    }
    Resource result;
    queue.device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, Sampled, nullptr, IID_PPV_ARGS(&result));
    return result;
}

D3D12_TEXTURE_COPY_LOCATION footprint(ID3D12Resource* buffer, DXGI_FORMAT format, UINT w, UINT h, UINT pitch)
{
    D3D12_TEXTURE_COPY_LOCATION location{};
    location.pResource = buffer;
    location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    location.PlacedFootprint.Footprint = { format, w, h, 1, pitch };
    return location;
}

UINT alignedPitch(UINT bytes)
{
    constexpr auto mask = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1;
    return (bytes + mask) & ~mask;
}

bool write(Commands& cmd, const Resource& image, UINT level, UINT x, UINT y, UINT w, UINT h,
           const std::byte* data, UINT row, UINT stride, UINT depth = 1)
{
    auto pitch = alignedPitch(row);
    auto staging = cmd.queue.buffer(UINT64(pitch) * h * depth, D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RANGE empty{};
    void* bytes{};
    if (!cmd.list || !image || !staging || FAILED(staging->Map(0, &empty, &bytes)))
        return false;
    for (std::size_t i = 0; i < h * depth; ++i)
        std::memcpy(static_cast<std::byte*>(bytes) + i * pitch, data + i * stride, row);
    staging->Unmap(0, nullptr);
    auto src = footprint(staging.Get(), image->GetDesc().Format, w, h, pitch);
    src.PlacedFootprint.Footprint.Depth = depth;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = image.Get();
    dst.SubresourceIndex = level;
    cmd.transition(image.Get(), Sampled, D3D12_RESOURCE_STATE_COPY_DEST, level);
    cmd.list->CopyTextureRegion(&dst, x, y, 0, &src, nullptr);
    cmd.transition(image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, Sampled, level);
    cmd.retained.push_back(staging);
    cmd.retained.push_back(image);
    return true;
}
} // namespace

Target::Target(Context& q, unsigned int w, unsigned int h, Attachment attachments, bool hdr) :
    gpu::RenderTarget(w, h, 1, hdr), queue(q),
    formats{ hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8, ColorFormat::None,
             attachments == Attachment::Color ? DepthFormat::None : DepthFormat::Depth24, 1 }
{
    color = makeImage(q, w, h, colorFormat(formats.color), 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    rtv = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    if (!color || !rtv)
        return;
    q.device->CreateRenderTargetView(color.Get(), nullptr, rtv->GetCPUDescriptorHandleForHeapStart());
    if (formats.depth == DepthFormat::None)
        return;
    bool stencil = util::is_set(attachments, Attachment::Stencil);
    if (stencil)
        formats.depth = DepthFormat::Depth24Stencil8;
    depth = makeImage(q, w, h, stencil ? DXGI_FORMAT_R24G8_TYPELESS : DXGI_FORMAT_R32_TYPELESS,
                      1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    dsv = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    if (!depth || !dsv)
        return;
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = depthFormat(formats.depth);
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    q.device->CreateDepthStencilView(depth.Get(), &view, dsv->GetCPUDescriptorHandleForHeapStart());
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    auto* t = dynamic_cast<const Target*>(&target);
    auto row = target.width() * 4;
    if (!t || target.useFloatColor() || output.size() != std::size_t(row) * target.height())
        return false;
    auto pitch = alignedPitch(row);
    auto staging = t->queue.buffer(UINT64(pitch) * target.height(), D3D12_HEAP_TYPE_READBACK);
    auto cmd = std::make_unique<Commands>(t->queue);
    if (!staging || !cmd->list)
        return false;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = t->color.Get();
    auto dst = footprint(staging.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, target.width(), target.height(), pitch);
    cmd->transition(t->color.Get(), Sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    cmd->transition(t->color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, Sampled);
    void* bytes{};
    if (!t->queue.submit(std::move(cmd), true) || FAILED(staging->Map(0, nullptr, &bytes)))
        return false;
    for (UINT y = 0; y < target.height(); ++y)
        std::memcpy(output.data() + y * row, static_cast<std::byte*>(bytes) + y * pitch, row);
    D3D12_RANGE empty{};
    staging->Unmap(0, &empty);
    return true;
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image.Reset();
    if (kind != Type::Image2D || !source.isValid() || face != 0)
        return;
    using P = engine::PixelFormat;
    DXGI_FORMAT format;
    UINT bytes = 4;
    switch (source.getFormat())
    {
    case P::RGBA: format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case P::sRGBA: format = gpu::sRGBRendering() ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case P::BGRA: format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case P::R8: format = DXGI_FORMAT_R8_UNORM; bytes = 1; break;
    case P::RG8: format = DXGI_FORMAT_R8G8_UNORM; bytes = 2; break;
    default: return;
    }
    UINT w = source.getWidth();
    UINT h = source.getHeight();
    UINT levels = mode == Mipmaps::Supplied ? source.getMipLevelCount() : 1;
    bool generate = mode == Mipmaps::Generate;
    image = makeImage(queue, w, h, format, generate ? 0 : UINT16(levels),
                      generate ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE);
    auto cmd = std::make_unique<Commands>(queue);
    for (UINT i = 0; i < levels; ++i)
    {
        if (!write(*cmd, image, i, 0, 0, w, h, source.getMipLevel(i), w * bytes, (w * bytes + 3) & ~3u))
        {
            image.Reset();
            return;
        }
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    if (!queue.submit(std::move(cmd)))
        image.Reset();
}

void Texture::uploadR8Volume(int w, int h, int d, std::span<const std::uint8_t> data)
{
    image.Reset();
    if (kind != Type::Volume || !gpu::validRaster(w, h, d, data.size(), D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION))
        return;
    image = makeImage(queue, w, h, DXGI_FORMAT_R8_UNORM, 1, D3D12_RESOURCE_FLAG_NONE, UINT16(d));
    auto cmd = std::make_unique<Commands>(queue);
    if (!write(*cmd, image, 0, 0, 0, w, h, std::as_bytes(data).data(), w, w, d) || !queue.submit(std::move(cmd)))
        image.Reset();
}

void Texture::uploadRGBA16F(int w, int h, int d, std::span<const std::byte> data)
{
    image.Reset();
    const bool volume = kind == Type::Volume;
    int limit = volume ? D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION : D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if ((!volume && d != 1) || !gpu::validRaster(w, h, d, data.size() / (4 * sizeof(float)), limit))
        return;
    image = makeImage(queue, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, 0,
                      volume ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                      volume ? UINT16(d) : 0);
    if (!image)
        return;
    auto cmd = std::make_unique<Commands>(queue);
    auto pixels = gpu::halfPixels(data, std::size_t(w) * h * d * 4);
    auto upload = [&](UINT level, int x, int y, int z, const auto* p)
    {
        return write(*cmd, image, level, 0, 0, x, y, reinterpret_cast<const std::byte*>(p), x * 8, x * 8, z);
    };
    bool ok = volume ? gpu::uploadVolumeLevels(w, h, d, std::move(pixels), upload)
                     : upload(0, w, h, 1, pixels.data());
    if (!ok || !queue.submit(std::move(cmd)))
        image.Reset();
}

void Texture::uploadRGBA8(int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || w <= 0 || h <= 0 || w > 16384 || h > 16384 || data.size() != std::size_t(w) * h * 4)
        return;
    image = makeImage(queue, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D12_RESOURCE_FLAG_NONE);
    auto cmd = std::make_unique<Commands>(queue);
    if (!write(*cmd, image, 0, 0, 0, w, h, std::as_bytes(data).data(), w * 4, w * 4) || !queue.submit(std::move(cmd)))
        image.Reset();
}

void Texture::updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || !image || image->GetDesc().Format != DXGI_FORMAT_R8_UNORM || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        UINT(x) + w > image->GetDesc().Width || UINT(y) + h > image->GetDesc().Height || data.size() < std::size_t(w) * h)
        return;
    auto cmd = std::make_unique<Commands>(queue);
    if (!write(*cmd, image, 0, x, y, w, h, std::as_bytes(data).data(), w, w) || !queue.submit(std::move(cmd)))
        image.Reset();
}

void Texture::generateMipmaps()
{
    if (!image)
        return;
    auto desc = image->GetDesc();
    if (desc.MipLevels < 2 || !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET))
        return;
    auto [it, inserted] = queue.mipPipelines.try_emplace(desc.Format);
    if (inserted)
    {
        Program shader(queue);
        shader.vertex = loadShader("mipmap_vs");
        shader.fragment = loadShader("mipmap_fs");
        gpu::VertexObject triangle(gpu::VertexObject::Primitive::Triangles);
        gpu::RenderTarget::Layout layout{};
        Pipeline pipeline({ shader, triangle.layout(), layout, {}, false }, shader, desc.Format);
        it->second = pipeline.handle;
    }
    auto cmd = std::make_unique<Commands>(queue);
    auto heap = queue.heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    if (!cmd->list || !it->second || !heap)
    {
        image.Reset();
        return;
    }
    auto* list = cmd->list.Get();
    list->SetGraphicsRootSignature(queue.root.Get());
    list->SetPipelineState(it->second.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Bindings bindings;
    bindings.images[0] = image;
    bindings.samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT level = 1; level < desc.MipLevels; ++level)
    {
        if (!bindings.apply(*cmd, level - 1, 1))
        {
            image.Reset();
            return;
        }
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = desc.Format;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipSlice = level;
        queue.device->CreateRenderTargetView(image.Get(), &view, rtv);
        cmd->transition(image.Get(), Sampled, D3D12_RESOURCE_STATE_RENDER_TARGET, level);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        LONG w = std::max(1L, LONG(desc.Width >> level));
        LONG h = std::max(1L, LONG(desc.Height >> level));
        D3D12_VIEWPORT viewport{ 0, 0, float(w), float(h), 0, 1 };
        D3D12_RECT rect{ 0, 0, w, h };
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &rect);
        list->DrawInstanced(3, 1, 0, 0);
        cmd->transition(image.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, Sampled, level);
    }
    if (!queue.submit(std::move(cmd)))
        image.Reset();
}

} // namespace celestia::d3d12
