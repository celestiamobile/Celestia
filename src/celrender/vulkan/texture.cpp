// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <bit>
#include <cstring>

#include <celimage/image.h>
#include <celimage/pixelformat.h>
#include <celrender/capabilities.h>
#include <celrender/offscreenvolume.h>

namespace celestia::vulkan
{
namespace
{
using U = vk::ImageUsageFlagBits;
using F = vk::Format;
using A = vk::ImageAspectFlagBits;
constexpr auto General = vk::ImageLayout::eGeneral;
constexpr auto Transfer = U::eTransferSrc | U::eTransferDst;

void write(Image& image, unsigned int level, vk::Offset3D offset, vk::Extent3D extent,
           const void* pixels, std::size_t size, unsigned int rowLength = 0)
{
    Storage staging(image.ctx, size, vk::BufferUsageFlagBits::eTransferSrc);
    std::memcpy(staging.data, pixels, size);
    auto cmd = image.ctx.begin();
    vk::BufferImageCopy copy(0, rowLength, 0, { A::eColor, level, 0, 1 }, offset, extent);
    cmd->copyBufferToImage(*staging.buffer, *image.image, General, copy);
    barrier(*cmd);
    image.ctx.submit(*cmd);
}
} // namespace

vk::Format colorFormat(gpu::RenderTarget::ColorFormat format)
{
    if (format == gpu::RenderTarget::ColorFormat::BGRA8)
        return F::eB8G8R8A8Unorm;
    if (format == gpu::RenderTarget::ColorFormat::None)
        return F::eUndefined;
    return format == gpu::RenderTarget::ColorFormat::RGBA16F ? F::eR16G16B16A16Sfloat : F::eR8G8B8A8Unorm;
}

vk::Format depthFormat(const Context& ctx, gpu::RenderTarget::DepthFormat format)
{
    if (format == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        return ctx.depthStencilFormat;
    return format == gpu::RenderTarget::DepthFormat::None ? F::eUndefined : F::eD32Sfloat;
}

Image::Image(Context& c, vk::Format f, vk::Extent2D size, unsigned int levels, vk::ImageUsageFlags usage,
             unsigned int volumeDepth, int samples) :
    ctx(c), format(f), extent(size), mipLevels(levels), volume(volumeDepth != 0)
{
    vk::Extent3D dimensions(size.width, size.height, std::max(1u, volumeDepth));
    if (samples == 1 || (usage & U::eDepthStencilAttachment))
        usage |= U::eSampled;
    vk::ImageCreateInfo info({}, volume ? vk::ImageType::e3D : vk::ImageType::e2D, f, dimensions, levels, 1,
                             samples == 4 ? vk::SampleCountFlagBits::e4 : vk::SampleCountFlagBits::e1,
                             vk::ImageTiling::eOptimal, usage);
    image = ctx.device->createImageUnique(info);
    auto req = ctx.device->getImageMemoryRequirements(*image);
    auto type = ctx.memoryType(req.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
    memory = ctx.device->allocateMemoryUnique({ req.size, type });
    ctx.device->bindImageMemory(*image, *memory, 0);
    vk::ImageAspectFlags aspect = (usage & U::eDepthStencilAttachment) ? A::eDepth : A::eColor;
    if (format == ctx.depthStencilFormat)
        aspect |= A::eStencil;
    vk::ImageSubresourceRange range(aspect, 0, levels, 0, 1);
    auto viewType = volume ? vk::ImageViewType::e3D : vk::ImageViewType::e2D;
    view = ctx.device->createImageViewUnique({ {}, *image, viewType, f, {}, range });
    if (aspect & A::eStencil)
    {
        vk::ImageSubresourceRange depthOnly(A::eDepth, 0, 1, 0, 1);
        sampledDepth = ctx.device->createImageViewUnique({ {}, *image, vk::ImageViewType::e2D, f, {}, depthOnly });
    }
    auto cmd = ctx.begin();
    vk::ImageMemoryBarrier init({}, vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
                                vk::ImageLayout::eUndefined, General, VK_QUEUE_FAMILY_IGNORED,
                                VK_QUEUE_FAMILY_IGNORED, *image, range);
    cmd->pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eAllCommands,
                         {}, {}, {}, init);
    ctx.submit(*cmd);
}

Target::Target(Context& c, unsigned int w, unsigned int h, Attachment bits, int count, bool hdr) :
    gpu::RenderTarget(w, h, count, hdr), ctx(c), attachments(bits),
    formats{ ColorFormat::None, ColorFormat::None, DepthFormat::None, count }
{
    vk::Extent2D size(w, h);
    auto makeColor = [&](ColorFormat format, auto& resolved, auto& multisampled)
    {
        resolved = std::make_shared<Image>(ctx, colorFormat(format), size, 1, U::eColorAttachment | U::eTransferSrc);
        if (isMultisample())
            multisampled = std::make_shared<Image>(ctx, colorFormat(format), size, 1, U::eColorAttachment, 0, count);
    };
    if (util::is_set(bits, Attachment::Color))
    {
        formats.color = hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8;
        makeColor(formats.color, color, multisampleColor);
    }
    if (util::is_set(bits, Attachment::Meter))
    {
        formats.meter = ColorFormat::RGBA16F;
        makeColor(formats.meter, meter, multisampleMeter);
    }
    if (util::is_set(bits, Attachment::Depth))
    {
        formats.depth = util::is_set(bits, Attachment::Stencil) ? DepthFormat::Depth24Stencil8 : DepthFormat::Depth24;
        depth = std::make_shared<Image>(ctx, depthFormat(ctx, formats.depth), size, 1, U::eDepthStencilAttachment, 0, count);
    }
}

namespace
{
vk::UniqueCommandBuffer copyRegion(const Image& image, Storage& staging, int x, int top, int w, int h)
{
    auto cmd = image.ctx.begin();
    vk::BufferImageCopy copy(0, 0, 0, { A::eColor, 0, 0, 1 }, { x, top, 0 }, vk::Extent3D(w, h, 1));
    cmd->copyImageToBuffer(*image.image, General, *staging.buffer, copy);
    vk::MemoryBarrier host(vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eHostRead);
    cmd->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, host, {}, {});
    return cmd;
}

class PixelReadback final : public gpu::PixelReadback
{
public:
    explicit PixelReadback(Context& c) :
        ctx(c), staging(c, sizeof(Pixel), vk::BufferUsageFlagBits::eTransferDst), fence(c.device->createFenceUnique({})) {}

    ~PixelReadback() override
    {
        if (pending())
            (void)ctx.device->waitForFences(1, &*fence, true, UINT64_MAX);
    }

    bool start(const gpu::RenderTarget& source) override
    {
        auto* native = dynamic_cast<const Target*>(&source);
        if (pending() || !native || &native->ctx != &ctx || !native->color || source.useFloatColor())
            return false;
        cmd = copyRegion(*native->color, staging, 0, 0, 1, 1);
        cmd->end();
        vk::SubmitInfo info;
        info.setCommandBuffers(*cmd);
        ctx.device->resetFences(*fence);
        if (ctx.queue.submit(1, &info, *fence) != vk::Result::eSuccess)
            return false;
        image = native->color;
        return true;
    }
    bool pending() const override { return image != nullptr; }
    Status poll(Pixel& pixel) override
    {
        if (!pending())
            return Status::Failed;
        const auto status = ctx.device->waitForFences(1, &*fence, true, 0);
        if (status == vk::Result::eTimeout)
            return Status::Pending;
        cmd.reset();
        image.reset();
        if (status != vk::Result::eSuccess)
            return Status::Failed;
        std::memcpy(pixel.data(), staging.data, sizeof(pixel));
        return Status::Ready;
    }

private:
    Context& ctx;
    Storage staging;
    vk::UniqueFence fence;
    std::shared_ptr<Image> image;
    vk::UniqueCommandBuffer cmd;
};
} // namespace

std::unique_ptr<gpu::PixelReadback> createReadback(Context& ctx)
{
    return std::make_unique<PixelReadback>(ctx);
}

bool readRegion(const gpu::RenderTarget& target, int x, int y, int w, int h, std::byte* output)
{
    auto* native = dynamic_cast<const Target*>(&target);
    if (!native || !native->color || target.useFloatColor() || !output || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > static_cast<int>(target.width()) - w || y > static_cast<int>(target.height()) - h)
        return false;
    auto& ctx = native->ctx;
    Storage staging(ctx, std::size_t(w) * h * 4, vk::BufferUsageFlagBits::eTransferDst);
    auto cmd = copyRegion(*native->color, staging, x, static_cast<int>(target.height()) - y - h, w, h);
    ctx.submit(*cmd);
    std::memcpy(output, staging.data, staging.size);
    return true;
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    return output.size() == std::size_t(target.width()) * target.height() * 4 &&
           readRegion(target, 0, 0, target.width(), target.height(), output.data());
}

DataTexture::DataTexture(Context& ctx, Format format, int w, int h)
{
    constexpr F formats[]{ F::eR8Unorm, F::eR8G8Unorm, F::eR16G16B16A16Sfloat, F::eR32G32B32A32Sfloat };
    image = std::make_shared<Image>(ctx, formats[static_cast<unsigned>(format)], vk::Extent2D(w, h), 1, U::eTransferDst);
    auto cmd = ctx.begin();
    cmd->clearColorImage(*image->image, General, vk::ClearColorValue{}, vk::ImageSubresourceRange(A::eColor, 0, 1, 0, 1));
    barrier(*cmd);
    ctx.submit(*cmd);
}

void DataTexture::update(const Region& region)
{
    const auto& [x, y, w, h, pixels] = region;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 ||
        unsigned(x) + w > image->extent.width || unsigned(y) + h > image->extent.height)
        return;
    const auto bytes = image->format == F::eR8Unorm ? 1u : image->format == F::eR8G8Unorm ? 2u : 16u;
    const auto pitch = (unsigned(w) * bytes + 3u) & ~3u;
    if (pixels.size() / pitch < unsigned(h))
        return;
    vk::Extent3D extent(w, h, 1);
    if (image->format == F::eR16G16B16A16Sfloat)
    {
        auto data = gpu::halfPixels(pixels, std::size_t(w) * h * 4);
        write(*image, 0, { x, y, 0 }, extent, data.data(), data.size() * sizeof(Eigen::half));
    }
    else
        write(*image, 0, { x, y, 0 }, extent, pixels.data(), std::size_t(pitch) * h, pitch / bytes);
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image.reset();
    if (kind != Type::Image2D || !source.isValid() || source.getMipLevelCount() <= 0 || face != 0 ||
        unsigned(source.getWidth()) > ctx.limits.maxImageDimension2D || unsigned(source.getHeight()) > ctx.limits.maxImageDimension2D)
        return;
    using P = engine::PixelFormat;
    const bool compressed = source.isCompressed();
    if (compressed && (!ctx.compressionBC || mode == Mipmaps::Generate ||
                       source.getWidth() % 4 || source.getHeight() % 4))
        return;
    F format;
    int bytes = 4;
    switch (source.getFormat())
    {
    case P::RGBA: format = F::eR8G8B8A8Unorm; break;
    case P::sRGBA: format = gpu::sRGBRendering() ? F::eR8G8B8A8Srgb : F::eR8G8B8A8Unorm; break;
    case P::BGRA: format = F::eB8G8R8A8Unorm; break;
    case P::R8: format = F::eR8Unorm; bytes = 1; break;
    case P::RG8: format = F::eR8G8Unorm; bytes = 2; break;
    case P::DXT1: format = F::eBc1RgbaUnormBlock; break;
    case P::DXT1_sRGBA: format = gpu::sRGBRendering() ? F::eBc1RgbaSrgbBlock : F::eBc1RgbaUnormBlock; break;
    case P::DXT3: format = F::eBc2UnormBlock; break;
    case P::DXT3_sRGBA: format = gpu::sRGBRendering() ? F::eBc2SrgbBlock : F::eBc2UnormBlock; break;
    case P::DXT5: format = F::eBc3UnormBlock; break;
    case P::DXT5_sRGBA: format = gpu::sRGBRendering() ? F::eBc3SrgbBlock : F::eBc3UnormBlock; break;
    case P::BC7: format = F::eBc7UnormBlock; break;
    case P::BC7_sRGBA: format = gpu::sRGBRendering() ? F::eBc7SrgbBlock : F::eBc7UnormBlock; break;
    default: return;
    }
    vk::Extent2D size(source.getWidth(), source.getHeight());
    int levels = mode == Mipmaps::Supplied ? source.getMipLevelCount() : 1;
    const int fullChain = std::bit_width(std::max(size.width, size.height));
    if (levels > fullChain)
        return;
    const int count = mode == Mipmaps::Generate ? fullChain : levels;
    image = std::make_shared<Image>(ctx, format, size, count, compressed ? U::eTransferDst : Transfer);
    for (int i = 0; i < levels; ++i)
    {
        vk::Extent3D extent(std::max(1u, size.width >> i), std::max(1u, size.height >> i), 1);
        auto pitch = (extent.width * bytes + 3) & ~3u;
        write(*image, i, {}, extent, source.getMipLevel(i), source.getMipLevelSize(i), compressed ? 0 : pitch / bytes);
    }
    if (count > levels)
    {
        image->mipmapsPending = true;
        generateMipmaps();
    }
}

void Texture::generateMipmaps()
{
    if (!image || !image->mipmapsPending)
        return;
    auto cmd = ctx.begin();
    int w = static_cast<int>(image->extent.width);
    int h = static_cast<int>(image->extent.height);
    for (unsigned int i = 1; i < image->mipLevels; ++i)
    {
        vk::ImageBlit blit;
        blit.srcSubresource = vk::ImageSubresourceLayers(A::eColor, i - 1, 0, 1);
        blit.dstSubresource = vk::ImageSubresourceLayers(A::eColor, i, 0, 1);
        blit.srcOffsets[1] = vk::Offset3D(w, h, 1);
        w = std::max(w / 2, 1);
        h = std::max(h / 2, 1);
        blit.dstOffsets[1] = vk::Offset3D(w, h, 1);
        cmd->blitImage(*image->image, General, *image->image, General, blit, vk::Filter::eLinear);
        barrier(*cmd);
    }
    ctx.submit(*cmd);
    image->mipmapsPending = false;
}

void Texture::uploadR8Volume(int w, int h, int d, std::span<const std::uint8_t> data)
{
    image.reset();
    if (kind != Type::Volume || !gpu::validRaster(w, h, d, data.size(), ctx.limits.maxImageDimension3D))
        return;
    image = std::make_shared<Image>(ctx, F::eR8Unorm, vk::Extent2D(w, h), 1, Transfer, d);
    write(*image, 0, {}, vk::Extent3D(w, h, d), data.data(), std::size_t(w) * h * d);
}

void Texture::uploadRGBA16F(int w, int h, int d, std::span<const std::byte> data)
{
    image.reset();
    const bool volume = kind == Type::Volume;
    auto limit = volume ? ctx.limits.maxImageDimension3D : ctx.limits.maxImageDimension2D;
    if ((!volume && d != 1) || !gpu::validRaster(w, h, d, data.size() / (4 * sizeof(float)), limit))
        return;
    auto levels = std::bit_width(unsigned(std::max({ w, h, d })));
    image = std::make_shared<Image>(ctx, F::eR16G16B16A16Sfloat, vk::Extent2D(w, h), levels, Transfer, volume ? d : 0);
    auto pixels = gpu::halfPixels(data, std::size_t(w) * h * d * 4);
    auto upload = [&](unsigned level, int x, int y, int z, const auto* p)
    {
        write(*image, level, {}, vk::Extent3D(x, y, z), p, std::size_t(x) * y * z * 8);
        return true;
    };
    if (volume)
        gpu::uploadVolumeLevels(w, h, d, std::move(pixels), upload);
    else
    {
        upload(0, w, h, 1, pixels.data());
        image->mipmapsPending = levels > 1;
    }
}

void Texture::uploadRGBA8(int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || !gpu::validRaster(w, h, 1, data.size() / 4, ctx.limits.maxImageDimension2D))
    {
        image.reset();
        return;
    }
    if (!image || image.use_count() != 1 || image->extent != vk::Extent2D(w, h) ||
        image->format != F::eR8G8B8A8Unorm || image->mipLevels != 1)
        image = std::make_shared<Image>(ctx, F::eR8G8B8A8Unorm, vk::Extent2D(w, h), 1, Transfer);
    write(*image, 0, {}, vk::Extent3D(w, h, 1), data.data(), std::size_t(w) * h * 4);
}

void Texture::updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || !image || image->format != F::eR8Unorm || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        unsigned(x) + w > image->extent.width || unsigned(y) + h > image->extent.height ||
        data.size() < std::size_t(w) * h)
        return;
    write(*image, 0, { x, y, 0 }, vk::Extent3D(w, h, 1), data.data(), data.size());
    image->mipmapsPending = image->mipLevels > 1;
}

} // namespace celestia::vulkan
