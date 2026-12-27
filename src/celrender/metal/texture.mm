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

Target::Target(Queue q, unsigned int w, unsigned int h, Attachment attachments, bool hdr) :
    gpu::RenderTarget(w, h, 1, hdr), queue(q),
    formats{ hdr ? ColorFormat::RGBA16F : ColorFormat::RGBA8, ColorFormat::None,
             attachments == Attachment::Color ? DepthFormat::None : DepthFormat::Depth24, 1 }
{
    if (util::is_set(attachments, Attachment::Stencil))
        formats.depth = DepthFormat::Depth24Stencil8;
    auto makeTexture = [&](MTLPixelFormat format)
    {
        auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModePrivate;
        return [q.device newTextureWithDescriptor:desc];
    };
    color = makeTexture(colorFormat(formats.color));
    if (formats.depth != DepthFormat::None)
        depth = makeTexture(depthFormat(formats.depth));
}

bool readRGBA8(const gpu::RenderTarget& target, std::span<std::byte> output)
{
    auto* t = dynamic_cast<const Target*>(&target);
    const std::size_t row = target.width() * 4;
    if (!t || target.useFloatColor() || output.size() != row * target.height())
        return false;
    auto buffer = [t->queue.device newBufferWithLength:output.size() options:MTLResourceStorageModeShared];
    if (!buffer)
        return false;
    auto cmd = [t->queue commandBuffer];
    auto blit = [cmd blitCommandEncoder];
    if (!blit)
        return false;
    [blit copyFromTexture:t->color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(target.width(), target.height(), 1) toBuffer:buffer destinationOffset:0
   destinationBytesPerRow:row destinationBytesPerImage:output.size()];
    [blit endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];
    if (cmd.status != MTLCommandBufferStatusCompleted)
        return false;
    std::memcpy(output.data(), buffer.contents, output.size());
    return true;
}

void Texture::upload(const engine::Image& source, Mipmaps mode, int face)
{
    image = nil;
    if (kind != Type::Image2D || !source.isValid() || face != 0)
        return;
    using P = engine::PixelFormat;
    MTLPixelFormat format;
    int bytes = 4;
    switch (source.getFormat())
    {
    case P::RGBA: format = MTLPixelFormatRGBA8Unorm; break;
    case P::sRGBA: format = gpu::sRGBRendering() ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm; break;
    case P::BGRA: format = MTLPixelFormatBGRA8Unorm; break;
    case P::R8: format = MTLPixelFormatR8Unorm; bytes = 1; break;
    case P::RG8: format = MTLPixelFormatRG8Unorm; bytes = 2; break;
    default: return;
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
        [image replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:i
                   withBytes:source.getMipLevel(i) bytesPerRow:(w * bytes + 3) & ~3];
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
    if (kind != Type::Image2D || w <= 0 || h <= 0 || data.size() != std::size_t(w) * h * 4)
        return;
    auto* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:w height:h mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    image = [queue.device newTextureWithDescriptor:desc];
    [image replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:data.data() bytesPerRow:w * 4];
}

void Texture::updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> data)
{
    if (kind != Type::Image2D || image.pixelFormat != MTLPixelFormatR8Unorm || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        unsigned(x) + w > image.width || unsigned(y) + h > image.height || data.size() < std::size_t(w) * h)
        return;
    // Order atlas writes after earlier submissions sampling this texture.
    auto staging = [queue.device newBufferWithBytes:data.data() length:std::size_t(w) * h options:MTLResourceStorageModeShared];
    if (!staging)
        return;
    auto cmd = [queue commandBuffer];
    auto blit = [cmd blitCommandEncoder];
    [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:w sourceBytesPerImage:std::size_t(w) * h
              sourceSize:MTLSizeMake(w, h, 1) toTexture:image destinationSlice:0 destinationLevel:0
       destinationOrigin:MTLOriginMake(x, y, 0)];
    [blit endEncoding];
    [cmd commit];
}

} // namespace celestia::metal
