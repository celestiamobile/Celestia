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
    return format == gpu::RenderTarget::ColorFormat::RGBA16F ? F::eR16G16B16A16Sfloat : F::eR8G8B8A8Unorm;
}

vk::Format depthFormat(const Context& ctx, gpu::RenderTarget::DepthFormat format)
{
    if (format == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        return ctx.depthStencilFormat;
    return format == gpu::RenderTarget::DepthFormat::None ? F::eUndefined : F::eD32Sfloat;
}

Image::Image(Context& c, vk::Format f, vk::Extent2D size, unsigned int levels, vk::ImageUsageFlags usage,
             unsigned int volumeDepth) :
    ctx(c), format(f), extent(size), mipLevels(levels), volume(volumeDepth != 0)
{
    vk::Extent3D dimensions(size.width, size.height, std::max(1u, volumeDepth));
    vk::ImageCreateInfo info({}, volume ? vk::ImageType::e3D : vk::ImageType::e2D, f, dimensions, levels, 1,
                             vk::SampleCountFlagBits::e1, vk::ImageTiling::eOptimal, usage | U::eSampled);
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

Target::Target(Context& ctx, unsigned int w, unsigned int h, Attachment attachments, bool hdr) :
    gpu::RenderTarget(w, h, 1, hdr),
    formats{ hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8, ColorFormat::None,
             attachments == Attachment::Color ? DepthFormat::None : DepthFormat::Depth24, 1 }
{
    vk::Extent2D size(w, h);
    if (util::is_set(attachments, Attachment::Stencil))
        formats.depth = DepthFormat::Depth24Stencil8;
    color = std::make_shared<Image>(ctx, colorFormat(formats.color), size, 1, U::eColorAttachment | U::eTransferSrc);
    if (formats.depth != DepthFormat::None)
        depth = std::make_shared<Image>(ctx, depthFormat(ctx, formats.depth), size, 1, U::eDepthStencilAttachment);
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    auto* native = dynamic_cast<const Target*>(&target);
    if (!native || target.useFloatColor() || output.size() != std::size_t(target.width()) * target.height() * 4)
        return false;
    auto& ctx = native->color->ctx;
    Storage staging(ctx, output.size(), vk::BufferUsageFlagBits::eTransferDst);
    auto cmd = ctx.begin();
    vk::BufferImageCopy copy(0, 0, 0, { A::eColor, 0, 0, 1 }, {}, { target.width(), target.height(), 1 });
    cmd->copyImageToBuffer(*native->color->image, General, *staging.buffer, copy);
    vk::MemoryBarrier host(vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eHostRead);
    cmd->pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, host, {}, {});
    ctx.submit(*cmd);
    std::memcpy(output.data(), staging.data, output.size());
    return true;
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image.reset();
    if (kind != Type::Image2D || !source.isValid() || face != 0)
        return;
    using P = engine::PixelFormat;
    F format;
    int bytes = 4;
    switch (source.getFormat())
    {
    case P::RGBA: format = F::eR8G8B8A8Unorm; break;
    case P::sRGBA: format = gpu::sRGBRendering() ? F::eR8G8B8A8Srgb : F::eR8G8B8A8Unorm; break;
    case P::BGRA: format = F::eB8G8R8A8Unorm; break;
    case P::R8: format = F::eR8Unorm; bytes = 1; break;
    case P::RG8: format = F::eR8G8Unorm; bytes = 2; break;
    default: return;
    }
    vk::Extent2D size(source.getWidth(), source.getHeight());
    int levels = mode == Mipmaps::Supplied ? source.getMipLevelCount() : 1;
    int count = mode == Mipmaps::Generate ? std::bit_width(std::max(size.width, size.height)) : levels;
    image = std::make_shared<Image>(ctx, format, size, count, Transfer);
    for (int i = 0; i < levels; ++i)
    {
        vk::Extent3D extent(std::max(1u, size.width >> i), std::max(1u, size.height >> i), 1);
        auto pitch = (extent.width * bytes + 3) & ~3u;
        write(*image, i, {}, extent, source.getMipLevel(i), source.getMipLevelSize(i), pitch / bytes);
    }
    if (count > levels)
        generateMipmaps();
}

void Texture::generateMipmaps()
{
    if (!image || image->volume || image->mipLevels < 2)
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
        upload(0, w, h, 1, pixels.data());
}

void Texture::uploadRGBA8(int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || w <= 0 || h <= 0 || data.size() != std::size_t(w) * h * 4)
        return;
    image = std::make_shared<Image>(ctx, F::eR8G8B8A8Unorm, vk::Extent2D(w, h), 1, Transfer);
    write(*image, 0, {}, vk::Extent3D(w, h, 1), data.data(), data.size());
}

void Texture::updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || !image || image->format != F::eR8Unorm || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        unsigned(x) + w > image->extent.width || unsigned(y) + h > image->extent.height ||
        data.size() < std::size_t(w) * h)
        return;
    write(*image, 0, { x, y, 0 }, vk::Extent3D(w, h, 1), data.data(), data.size());
}

} // namespace celestia::vulkan
