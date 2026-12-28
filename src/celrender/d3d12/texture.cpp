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
    if (format == gpu::RenderTarget::ColorFormat::None)
        return DXGI_FORMAT_UNKNOWN;
    if (format == gpu::RenderTarget::ColorFormat::BGRA8)
        return DXGI_FORMAT_B8G8R8A8_UNORM;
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
                   UINT16 volumeDepth = 0, UINT samples = 1)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{ D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, w, h, 1, levels, format,
                              { samples, 0 }, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags };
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
           const std::byte* data, UINT row, UINT stride, UINT depth = 1, bool compressed = false)
{
    auto pitch = alignedPitch(row);
    const auto rows = compressed ? (h + 3) / 4 : h;
    auto staging = cmd.queue.buffer(UINT64(pitch) * rows * depth, D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RANGE empty{};
    void* bytes{};
    if (!cmd.list || !image || !staging || FAILED(staging->Map(0, &empty, &bytes)))
        return false;
    for (std::size_t i = 0; i < rows * depth; ++i)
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

DataTexture::DataTexture(Context& q, Format format, UINT w, UINT h) : queue(q)
{
    DXGI_FORMAT native;
    switch (format)
    {
    case Format::R8: native = DXGI_FORMAT_R8_UNORM; break;
    case Format::RG8: native = DXGI_FORMAT_R8G8_UNORM; break;
    case Format::RGBA16F: native = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
    case Format::RGBA32F: native = DXGI_FORMAT_R32G32B32A32_FLOAT; break;
    default: return;
    }
    image = makeImage(q, w, h, native, 1, D3D12_RESOURCE_FLAG_NONE);
}

void DataTexture::update(const Region& region)
{
    if (!image || region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0)
        return;
    const auto desc = image->GetDesc();
    const UINT w = region.width, h = region.height;
    if (UINT(region.x) + w > desc.Width || UINT(region.y) + h > desc.Height)
        return;
    const UINT bytes = desc.Format == DXGI_FORMAT_R8_UNORM ? 1u : desc.Format == DXGI_FORMAT_R8G8_UNORM ? 2u : 16u;
    UINT row = w * bytes;
    UINT stride = (row + 3) & ~3u;
    if (region.pixels.size() / stride < h)
        return;
    const auto* data = region.pixels.data();
    std::vector<Eigen::half> converted;
    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
    {
        converted = gpu::halfPixels(region.pixels, std::size_t(w) * h * 4);
        data = reinterpret_cast<const std::byte*>(converted.data());
        row = stride = w * 8;
    }
    auto cmd = std::make_unique<Commands>(queue);
    if (!write(*cmd, image, 0, region.x, region.y, w, h, data, row, stride) || !queue.submit(std::move(cmd)))
        image.Reset();
}

bool Target::isValid() const
{
    return (formats.color == ColorFormat::None || (color && rtv && (!isMultisample() || multisampleColor))) &&
           (formats.meter == ColorFormat::None || (meter && (!isMultisample() || multisampleMeter))) &&
           (formats.depth == DepthFormat::None || (depth && dsv));
}

Target::Target(Context& q, unsigned int w, unsigned int h, Attachment flags, int count, bool hdr) :
    gpu::RenderTarget(w, h, count, hdr), queue(q), attachments(flags),
    formats{ flags == Attachment::Depth ? ColorFormat::None : hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8,
             util::is_set(flags, Attachment::Meter) ? ColorFormat::RGBA16F : ColorFormat::None,
             flags == Attachment::Color ? DepthFormat::None :
                 util::is_set(flags, Attachment::Stencil) ? DepthFormat::Depth24Stencil8 : DepthFormat::Depth24, count }
{
    if (formats.color != ColorFormat::None)
    {
        rtv = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, formats.meter == ColorFormat::None ? 1 : 2);
        if (!rtv)
            return;
        auto handle = rtv->GetCPUDescriptorHandleForHeapStart();
        auto createColor = [&](Resource& resolved, Resource& msaa, ColorFormat format)
        {
            resolved = makeImage(q, w, h, colorFormat(format), 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
            if (isMultisample())
                msaa = makeImage(q, w, h, colorFormat(format), 1, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 0, count);
            auto& render = isMultisample() ? msaa : resolved;
            if (render)
                q.device->CreateRenderTargetView(render.Get(), nullptr, handle);
        };
        createColor(color, multisampleColor, formats.color);
        if (formats.meter != ColorFormat::None)
        {
            handle.ptr += q.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            createColor(meter, multisampleMeter, formats.meter);
        }
    }
    if (formats.depth == DepthFormat::None)
        return;
    bool stencil = util::is_set(attachments, Attachment::Stencil);
    depth = makeImage(q, w, h, stencil ? DXGI_FORMAT_R24G8_TYPELESS : DXGI_FORMAT_R32_TYPELESS,
                      1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, 0, count);
    dsv = q.heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    if (!depth || !dsv)
        return;
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = depthFormat(formats.depth);
    view.ViewDimension = isMultisample() ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    q.device->CreateDepthStencilView(depth.Get(), &view, dsv->GetCPUDescriptorHandleForHeapStart());
}

namespace
{
bool copyRegion(const Target& target, const Resource& staging, UINT x, UINT top, UINT w, UINT h, bool wait)
{
    auto cmd = std::make_unique<Commands>(target.queue);
    if (!staging || !cmd->list || target.formats.color != gpu::RenderTarget::ColorFormat::RGBA8)
        return false;
    cmd->retained.push_back(staging);
    cmd->retained.push_back(target.color);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = target.color.Get();
    auto dst = footprint(staging.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, w, h, alignedPitch(w * 4));
    D3D12_BOX box{ x, top, 0, x + w, top + h, 1 };
    cmd->transition(src.pResource, Sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    cmd->transition(src.pResource, D3D12_RESOURCE_STATE_COPY_SOURCE, Sampled);
    return target.queue.submit(std::move(cmd), wait);
}

struct PixelReadback final : gpu::PixelReadback
{
    explicit PixelReadback(Context& q) :
        queue(q), staging(q.buffer(alignedPitch(sizeof(Pixel)), D3D12_HEAP_TYPE_READBACK)) {}

    bool start(const gpu::RenderTarget& source) override
    {
        auto* target = dynamic_cast<const Target*>(&source);
        if (pending() || !target || &target->queue != &queue || !copyRegion(*target, staging, 0, 0, 1, 1, false))
            return false;
        serial = queue.serial;
        return true;
    }
    bool pending() const override { return serial != 0; }
    Status poll(Pixel& pixel) override
    {
        if (!pending())
            return Status::Failed;
        const auto completed = queue.fence->GetCompletedValue();
        if (completed < serial)
            return Status::Pending;
        serial = 0;
        void* bytes{};
        D3D12_RANGE range{ 0, sizeof(Pixel) };
        if (completed == UINT64_MAX || FAILED(staging->Map(0, &range, &bytes)))
            return Status::Failed;
        std::memcpy(pixel.data(), bytes, sizeof(Pixel));
        D3D12_RANGE empty{};
        staging->Unmap(0, &empty);
        return Status::Ready;
    }

    Context& queue;
    Resource staging;
    UINT64 serial{};
};
} // namespace

std::unique_ptr<gpu::PixelReadback> createReadback(Context& queue)
{
    auto result = std::make_unique<PixelReadback>(queue);
    return result->staging ? std::move(result) : nullptr;
}

bool readRegion(const Target& target, int x, int y, int width, int height, std::byte* output)
{
    if (!output || x < 0 || y < 0 || width <= 0 || height <= 0 || x > int(target.width()) - width ||
        y > int(target.height()) - height || target.formats.color != gpu::RenderTarget::ColorFormat::RGBA8)
        return false;
    const UINT row = width * 4;
    const auto pitch = alignedPitch(row);
    auto& staging = target.queue.frameReadback;
    const auto size = UINT64(pitch) * height;
    if (!staging || staging->GetDesc().Width != size)
        staging = target.queue.buffer(size, D3D12_HEAP_TYPE_READBACK);
    void* bytes{};
    if (!copyRegion(target, staging, x, target.height() - y - height, width, height, true) ||
        FAILED(staging->Map(0, nullptr, &bytes)))
        return false;
    for (int i = 0; i < height; ++i)
        std::memcpy(output + i * row, static_cast<std::byte*>(bytes) + i * pitch, row);
    D3D12_RANGE empty{};
    staging->Unmap(0, &empty);
    return true;
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    auto* native = dynamic_cast<const Target*>(&target);
    return native && output.size() == std::size_t(target.width()) * target.height() * 4 &&
           readRegion(*native, 0, 0, target.width(), target.height(), output.data());
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image.Reset();
    if (kind != Type::Image2D || !source.isValid() || face != 0)
        return;
    using P = engine::PixelFormat;
    DXGI_FORMAT format;
    const bool compressed = source.isCompressed();
    if (compressed && (mode == Mipmaps::Generate || source.getWidth() % 4 || source.getHeight() % 4))
        return;
    const bool srgb = gpu::sRGBRendering();
    UINT bytes = 4;
    switch (source.getFormat())
    {
    case P::RGBA: format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case P::sRGBA: format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case P::BGRA: format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case P::R8: format = DXGI_FORMAT_R8_UNORM; bytes = 1; break;
    case P::RG8: format = DXGI_FORMAT_R8G8_UNORM; bytes = 2; break;
    case P::DXT1: format = DXGI_FORMAT_BC1_UNORM; break;
    case P::DXT1_sRGBA: format = srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM; break;
    case P::DXT3: format = DXGI_FORMAT_BC2_UNORM; break;
    case P::DXT3_sRGBA: format = srgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM; break;
    case P::DXT5: format = DXGI_FORMAT_BC3_UNORM; break;
    case P::DXT5_sRGBA: format = srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM; break;
    case P::BC7: format = DXGI_FORMAT_BC7_UNORM; break;
    case P::BC7_sRGBA: format = srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM; break;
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
        const UINT row = compressed ? source.getMipLevelSize(i) / ((h + 3) / 4) : w * bytes;
        if (!write(*cmd, image, i, 0, 0, w, h, source.getMipLevel(i), row, (row + 3) & ~3u, 1, compressed))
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
    if (kind != Type::Image2D || w <= 0 || h <= 0 || w > 16384 || h > 16384 || data.size() < std::size_t(w) * h * 4)
    {
        image.Reset();
        return;
    }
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
        shader.root = queue.rootFor(1);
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
    list->SetGraphicsRootSignature(queue.rootFor(1).Get());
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
