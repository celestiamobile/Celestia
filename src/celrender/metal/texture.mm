// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>

#include <celimage/image.h>
#include <celimage/pixelformat.h>
#include <celrender/capabilities.h>
#include <celrender/offscreenvolume.h>

namespace celestia::metal
{

MTLPixelFormat colorFormat(gpu::RenderTarget::ColorFormat format)
{
    using F = gpu::RenderTarget::ColorFormat;
    switch (format)
    {
    case F::RGBA8: return MTLPixelFormatRGBA8Unorm;
    case F::RGBA16F: return MTLPixelFormatRGBA16Float;
    case F::BGRA8: return MTLPixelFormatBGRA8Unorm;
    default: return MTLPixelFormatInvalid;
    }
}

MTLPixelFormat depthFormat(gpu::RenderTarget::DepthFormat format)
{
    using F = gpu::RenderTarget::DepthFormat;
    switch (format)
    {
    case F::Depth24: return MTLPixelFormatDepth32Float;
    case F::Depth24Stencil8: return MTLPixelFormatDepth32Float_Stencil8;
    default: return MTLPixelFormatInvalid;
    }
}

Target::Target(Queue q, unsigned int w, unsigned int h, Attachment bits, int count, bool hdr) :
    gpu::RenderTarget(w, h, count, hdr), queue(q), attachments(bits),
    formats{ bits == Attachment::Depth ? ColorFormat::None : hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8,
             util::is_set(bits, Attachment::Meter) ? ColorFormat::RGBA16F : ColorFormat::None,
             bits == Attachment::Color ? DepthFormat::None : DepthFormat::Depth24, count }
{
    if (util::is_set(attachments, Attachment::Stencil))
        formats.depth = DepthFormat::Depth24Stencil8;
    auto makeTexture = [&](MTLPixelFormat format, int samples, bool sampled)
    {
        auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
        desc.textureType = samples > 1 ? MTLTextureType2DMultisample : MTLTextureType2D;
        desc.sampleCount = samples;
        desc.usage = sampled ? MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead : MTLTextureUsageRenderTarget;
        desc.storageMode = MTLStorageModePrivate;
        return [q.device newTextureWithDescriptor:desc];
    };
    if (formats.color != ColorFormat::None)
    {
        color = makeTexture(colorFormat(formats.color), 1, true);
        if (isMultisample())
            multisampleColor = makeTexture(colorFormat(formats.color), count, false);
    }
    if (formats.meter != ColorFormat::None)
    {
        meter = makeTexture(colorFormat(formats.meter), 1, true);
        if (isMultisample())
            multisampleMeter = makeTexture(colorFormat(formats.meter), count, false);
    }
    if (formats.depth != DepthFormat::None)
        depth = makeTexture(depthFormat(formats.depth), count, true);
}

bool Target::isValid() const
{
    return (formats.color == ColorFormat::None || (color && (!isMultisample() || multisampleColor))) &&
           (formats.meter == ColorFormat::None || (meter && (!isMultisample() || multisampleMeter))) &&
           (formats.depth == DepthFormat::None || depth);
}

namespace
{
id<MTLCommandBuffer> copyPixels(const Target& target, MTLRegion region, id<MTLBuffer> buffer, std::size_t pitch)
{
    auto cmd = [target.queue commandBuffer];
    auto blit = [cmd blitCommandEncoder];
    if (!blit)
        return nil;
    [blit copyFromTexture:target.color sourceSlice:0 sourceLevel:0 sourceOrigin:region.origin
               sourceSize:region.size toBuffer:buffer destinationOffset:0
   destinationBytesPerRow:pitch destinationBytesPerImage:0];
    [blit endEncoding];
    [cmd commit];
    return cmd;
}

class Readback final : public gpu::PixelReadback
{
public:
    Readback(Queue q, id<MTLBuffer> b) : queue(q), buffer(b) {}
    bool start(const gpu::RenderTarget& source) override
    {
        auto* t = dynamic_cast<const Target*>(&source);
        if (pending() || !t || t->queue != queue || t->color.pixelFormat != MTLPixelFormatRGBA8Unorm)
            return false;
        command = copyPixels(*t, MTLRegionMake2D(0, 0, 1, 1), buffer, buffer.length);
        return pending();
    }
    bool pending() const override { return command != nil; }
    Status poll(Pixel& pixel) override
    {
        if (!command)
            return Status::Failed;
        const auto status = command.status;
        if (status != MTLCommandBufferStatusCompleted && status != MTLCommandBufferStatusError)
            return Status::Pending;
        command = nil;
        if (status == MTLCommandBufferStatusError)
            return Status::Failed;
        std::memcpy(pixel.data(), buffer.contents, pixel.size());
        return Status::Ready;
    }

private:
    Queue queue;
    id<MTLBuffer> buffer;
    id<MTLCommandBuffer> command;
};
} // namespace

std::unique_ptr<gpu::PixelReadback> createPixelReadback(Queue queue)
{
    auto buffer = [queue.device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    return buffer ? std::make_unique<Readback>(queue, buffer) : nullptr;
}

bool readRegion(const Target& target, int x, int y, int w, int h, std::byte* output)
{
    if (!output || target.color.pixelFormat != MTLPixelFormatRGBA8Unorm || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > static_cast<int>(target.width()) - w || y > static_cast<int>(target.height()) - h)
        return false;
    const std::size_t row = w * 4;
    const auto pitch = (row + 255u) & ~std::size_t(255);
    if (pitch * h > target.queue.device.maxBufferLength)
        return false;
    auto buffer = [target.queue.device newBufferWithLength:pitch * h options:MTLResourceStorageModeShared];
    if (!buffer)
        return false;
    auto cmd = copyPixels(target, MTLRegionMake2D(x, target.height() - y - h, w, h), buffer, pitch);
    [cmd waitUntilCompleted];
    if (cmd.status != MTLCommandBufferStatusCompleted)
        return false;
    auto* data = static_cast<const std::byte*>(buffer.contents);
    for (int i = 0; i < h; ++i)
        std::memcpy(output + row * i, data + pitch * i, row);
    return true;
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    auto* t = dynamic_cast<const Target*>(&target);
    return t && output.size() == std::size_t(target.width()) * target.height() * 4 &&
           readRegion(*t, 0, 0, target.width(), target.height(), output.data());
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image = nil;
    if (kind != Type::Image2D || !source.isValid() || source.getMipLevelCount() <= 0 || face != 0 ||
        source.getWidth() > 16384 || source.getHeight() > 16384)
        return;
    using P = engine::PixelFormat;
    MTLPixelFormat format;
    const bool compressed = source.isCompressed();
    switch (source.getFormat())
    {
    case P::RGBA: format = MTLPixelFormatRGBA8Unorm; break;
    case P::sRGBA: format = gpu::sRGBRendering() ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm; break;
    case P::BGRA: format = MTLPixelFormatBGRA8Unorm; break;
    case P::R8: format = MTLPixelFormatR8Unorm; break;
    case P::RG8: format = MTLPixelFormatRG8Unorm; break;
    default:
        if (mode == Mipmaps::Generate || source.getWidth() % 4 || source.getHeight() % 4)
            return;
        if (@available(macOS 11.0, iOS 16.4, *))
        {
            if (!queue.device.supportsBCTextureCompression)
                return;
            const bool srgb = gpu::sRGBRendering();
            switch (source.getFormat())
            {
            case P::DXT1: format = MTLPixelFormatBC1_RGBA; break;
            case P::DXT1_sRGBA: format = srgb ? MTLPixelFormatBC1_RGBA_sRGB : MTLPixelFormatBC1_RGBA; break;
            case P::DXT3: format = MTLPixelFormatBC2_RGBA; break;
            case P::DXT3_sRGBA: format = srgb ? MTLPixelFormatBC2_RGBA_sRGB : MTLPixelFormatBC2_RGBA; break;
            case P::DXT5: format = MTLPixelFormatBC3_RGBA; break;
            case P::DXT5_sRGBA: format = srgb ? MTLPixelFormatBC3_RGBA_sRGB : MTLPixelFormatBC3_RGBA; break;
            case P::BC7: format = MTLPixelFormatBC7_RGBAUnorm; break;
            case P::BC7_sRGBA: format = srgb ? MTLPixelFormatBC7_RGBAUnorm_sRGB : MTLPixelFormatBC7_RGBAUnorm; break;
            default: return;
            }
        }
        else
            return;
    }
    int w = source.getWidth();
    int h = source.getHeight();
    auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h
                                                               mipmapped:mode == Mipmaps::Generate];
    int levels = mode == Mipmaps::Supplied ? source.getMipLevelCount() : 1;
    if (mode == Mipmaps::Supplied)
        desc.mipmapLevelCount = levels;
    desc.usage = MTLTextureUsageShaderRead;
    image = [queue.device newTextureWithDescriptor:desc];
    for (int i = 0; i < levels; ++i)
    {
        const auto rows = compressed ? (h + 3) / 4 : h;
        [image replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:i
                   withBytes:source.getMipLevel(i) bytesPerRow:source.getMipLevelSize(i) / rows];
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
    if (mode == Mipmaps::Generate)
        generateMipmaps();
}

void Texture::generateMipmaps()
{
    if (kind == Type::Volume || image.mipmapLevelCount < 2)
        return;
    auto cmd = [queue commandBuffer];
    auto blit = [cmd blitCommandEncoder];
    [blit generateMipmapsForTexture:image];
    [blit endEncoding];
    [cmd commit];
}

void Texture::uploadR8Volume(int w, int h, int d, std::span<const std::uint8_t> data)
{
    image = nil;
    if (kind != Type::Volume || !gpu::validRaster(w, h, d, data.size(), 2048))
        return;
    auto* desc = [MTLTextureDescriptor new];
    desc.textureType = MTLTextureType3D;
    desc.pixelFormat = MTLPixelFormatR8Unorm;
    desc.width = w;
    desc.height = h;
    desc.depth = d;
    desc.usage = MTLTextureUsageShaderRead;
    image = [queue.device newTextureWithDescriptor:desc];
    [image replaceRegion:MTLRegionMake3D(0, 0, 0, w, h, d) mipmapLevel:0 slice:0
               withBytes:data.data() bytesPerRow:w bytesPerImage:w * h];
}

void Texture::uploadRGBA16F(int w, int h, int d, std::span<const std::byte> data)
{
    image = nil;
    const bool volume = kind == Type::Volume;
    if ((!volume && d != 1) || !gpu::validRaster(w, h, d, data.size() / (4 * sizeof(float)), volume ? 2048 : 16384))
        return;
    auto* desc = [MTLTextureDescriptor new];
    desc.textureType = volume ? MTLTextureType3D : MTLTextureType2D;
    desc.pixelFormat = MTLPixelFormatRGBA16Float;
    desc.width = w;
    desc.height = h;
    desc.depth = d;
    desc.mipmapLevelCount = std::bit_width(unsigned(std::max({ w, h, d })));
    desc.usage = MTLTextureUsageShaderRead;
    image = [queue.device newTextureWithDescriptor:desc];
    if (!image)
        return;
    auto pixels = gpu::halfPixels(data, std::size_t(w) * h * d * 4);
    if (!volume)
    {
        [image replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:pixels.data() bytesPerRow:w * 8];
        return;
    }
    gpu::uploadVolumeLevels(w, h, d, std::move(pixels), [&](unsigned level, int x, int y, int z, const auto* p)
    {
        [image replaceRegion:MTLRegionMake3D(0, 0, 0, x, y, z) mipmapLevel:level slice:0
                   withBytes:p bytesPerRow:x * 8 bytesPerImage:x * y * 8];
        return true;
    });
}

void Texture::uploadRGBA8(int w, int h, std::span<const std::uint8_t> data)
{
    image = nil;
    if (kind != Type::Image2D || !gpu::validRaster(w, h, 1, data.size() / 4, 16384))
        return;
    auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:w height:h mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    image = [queue.device newTextureWithDescriptor:desc];
    [image replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:data.data() bytesPerRow:w * 4];
}

static void updateRegion(Queue queue, id<MTLTexture> image, MTLRegion region, const void* data, std::size_t row)
{
    // Order atlas writes after earlier submissions sampling this texture.
    const auto pitch = (row + 255u) & ~std::size_t(255);
    if (pitch * region.size.height > queue.device.maxBufferLength)
        return;
    auto staging = [queue.device newBufferWithLength:pitch * region.size.height options:MTLResourceStorageModeShared];
    if (!staging)
        return;
    auto* dst = static_cast<std::byte*>(staging.contents);
    for (std::size_t i = 0; i < region.size.height; ++i)
        std::memcpy(dst + i * pitch, static_cast<const std::byte*>(data) + i * row, row);
    auto cmd = [queue commandBuffer];
    auto blit = [cmd blitCommandEncoder];
    [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:0
              sourceSize:region.size toTexture:image destinationSlice:0 destinationLevel:0
       destinationOrigin:region.origin];
    [blit endEncoding];
    [cmd commit];
}

void Texture::updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || image.pixelFormat != MTLPixelFormatR8Unorm || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        unsigned(x) + w > image.width || unsigned(y) + h > image.height || data.size() < std::size_t(w) * h)
        return;
    updateRegion(queue, image, MTLRegionMake2D(x, y, w, h), data.data(), w);
}

void DataTexture::update(const Region& r)
{
    if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 ||
        unsigned(r.x) + r.width > image.width || unsigned(r.y) + r.height > image.height)
        return;
    const auto format = image.pixelFormat;
    const auto bytes = format == MTLPixelFormatR8Unorm ? 1u : format == MTLPixelFormatRG8Unorm ? 2u : 16u;
    const auto row = (r.width * bytes + 3u) & ~3u;
    if (r.pixels.size() / row < unsigned(r.height))
        return;
    auto region = MTLRegionMake2D(r.x, r.y, r.width, r.height);
    if (format == MTLPixelFormatRGBA16Float)
    {
        auto half = gpu::halfPixels(r.pixels, std::size_t(r.width) * r.height * 4);
        updateRegion(queue, image, region, half.data(), r.width * 8);
    }
    else
        updateRegion(queue, image, region, r.pixels.data(), row);
}

} // namespace celestia::metal
