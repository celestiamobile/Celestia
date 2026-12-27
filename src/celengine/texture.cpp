// texture.cpp
//
// Copyright (C) 2001-2003, Chris Laurel
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <future>
#include <optional>
#include <span>

#include <celrender/gl/sampledtexture.h>
#include <celrender/gl/sampler.h>
#include <celrender/gl/device.h>
#include <celutil/filetype.h>
#include <celutil/gettext.h>
#include <celutil/logger.h>
#include "texture.h"
#include "virtualtex.h"


using namespace celestia;
using celestia::util::GetLogger;
using celestia::engine::Image;
using celestia::engine::PixelFormat;
using gpu::SampledTexture;
using Mipmaps = SampledTexture::Mipmaps;

std::unique_ptr<gpu::DataTexture>
gl::Device::createDataTexture(gpu::DataTexture::Format format, int width, int height, gpu::Sampler sampler,
                              std::span<const gpu::DataTexture::Region> initial)
{
    return gl::DataTexture::create(format, width, height, sampler, initial);
}

std::unique_ptr<gpu::SamplerState>
gl::Device::createSampler(const gpu::Sampler& sampler)
{
#ifdef GL_ES
    using Address = gpu::Sampler::AddressMode;
    if (!OES_texture_border_clamp && (sampler.wrapS == Address::BorderClamp || sampler.wrapT == Address::BorderClamp))
        return nullptr;
#endif
    auto state = std::make_unique<gl::SamplerState>();
    if (state->id == 0)
        return nullptr;
    gl::SampledTexture::configureSampler(sampler, [&](GLenum param, GLint value)
    {
        glSamplerParameteri(state->id, param, value);
    });
    return state;
}

std::unique_ptr<SampledTexture>
gl::Device::createSampledTexture(gpu::SampledTexture::Type type, const gpu::Sampler& sampler)
{
    return std::make_unique<gl::SampledTexture>(type, sampler);
}

int
gpu::SampledTexture::maxSize()
{
    return gl::maxTextureSize;
}

bool
gpu::SampledTexture::needsRGBAExpansion(PixelFormat format, bool generateMipmaps)
{
    return gl::SampledTexture::needsRGBAExpansion(format, generateMipmaps);
}

void
gpu::SampledTexture::unbind(Type type, TextureSlot slot)
{
    gl::SampledTexture::unbind(type, slot);
}

namespace
{

int PreferredTextureAnisotropy = 8; // NOSONAR

int
getCompressedBlockSize(PixelFormat format)
{
    switch (format)
    {
    case PixelFormat::DXT1:
    case PixelFormat::DXT1_sRGBA:
        return 8;
    default:
        return 16;
    }
}

int
ilog2(unsigned int x)
{
    int n = -1;

    while (x != 0)
    {
        x >>= 1;
        n++;
    }

    return n;
}

int
CalcMipLevelCount(int w, int h)
{
    return std::max(ilog2(w), ilog2(h)) + 1;
}

bool
needsTiling(const Image& img, int limit)
{
    return limit > 0 && (img.getWidth() > limit || img.getHeight() > limit);
}

Mipmaps
mipmapsFor(const Image& image, Texture::MipMapMode mode)
{
    if (mode == Texture::NoMipMaps)
        return Mipmaps::None;
    if (image.getMipLevelCount() == CalcMipLevelCount(image.getWidth(), image.getHeight()))
        return Mipmaps::Supplied;
    return image.isCompressed() ? Mipmaps::None : Mipmaps::Generate;
}

int
expansionLevels(const Image& img, Texture::MipMapMode mode, const gpu::Device* device)
{
    const auto mipmaps = mipmapsFor(img, mode);
    const bool generate = mipmaps == Mipmaps::Generate;
    const bool expand = device ? device->needsRGBAExpansion(img.getFormat(), generate)
                               : SampledTexture::needsRGBAExpansion(img.getFormat(), generate);
    if (!expand)
        return 0;
    return mipmaps == Mipmaps::Supplied ? img.getMipLevelCount() : 1;
}

// Direct callers (e.g. procedural images) have no decode job. Start the
// conversion before texture creation; queued images are already upload-ready.
std::shared_future<Image>
prepareDirectUpload(const gpu::Device& device, const Image& img, Texture::MipMapMode mode)
{
    int levels = expansionLevels(img, mode, &device);
    if (levels == 0)
        return {};
    return std::async(std::launch::async, &Image::expandedRGBA, &img, levels);
}

} // end unnamed namespace

std::size_t
celestia::engine::TextureExpansionBytes(const Image& image, Texture::MipMapMode mode, const gpu::Device* device)
{
    if (needsTiling(image, device ? device->maxTextureSize() : SampledTexture::maxSize()))
        return 0;
    std::size_t bytes = 0;
    for (int mip = expansionLevels(image, mode, device) - 1; mip >= 0; --mip)
        bytes += 4u * std::max(1, image.getWidth() >> mip) * std::max(1, image.getHeight() >> mip);
    return bytes;
}

void
celestia::engine::PrepareTextureForUpload(Image& image, Texture::MipMapMode mode, const gpu::Device* device)
{
    if (needsTiling(image, device ? device->maxTextureSize() : SampledTexture::maxSize()))
        return;
    if (int levels = expansionLevels(image, mode, device); levels != 0)
        image = image.expandedRGBA(levels);
}

namespace
{
struct TileSpan
{
    int start;
    int length;
    float offset;
    float scale;
};

TileSpan tileSpan(int size, int count, int index)
{
    if (size % count == 0)
        return { index * (size / count), size / count, 0.0f, 1.0f };

    // Sphere patches have equal angular widths. Include both linear-filter
    // taps at fractional boundaries and map the patch into that texel range.
    const double step = static_cast<double>(size) / count;
    const double origin = index * step;
    const int start = std::max(0, static_cast<int>(std::floor(origin - 0.5)));
    const int end = std::min(size, static_cast<int>(std::ceil(origin + step + 0.5)));
    const int length = end - start;
    return { start, length, static_cast<float>((origin - start) / length), static_cast<float>(step / length) };
}

int tileCount(int size, int limit)
{
    const int count = engine::TextureTileCount(size, limit);
    if (size % count == 0)
        return count;
    for (int i = 0; i < count; ++i)
        if (tileSpan(size, count, i).length > limit)
            return count * 2;
    return count;
}
}

std::unique_ptr<Texture>
CreateTextureFromImage(gpu::Device& device, const Image& img,
                       Texture::AddressMode addressMode,
                       Texture::MipMapMode mipMode)
{
    std::unique_ptr<Texture> tex = nullptr;

    const int maxDim = device.maxTextureSize();
    if (needsTiling(img, maxDim))
    {
        const int uSplit = tileCount(img.getWidth(), maxDim);
        const int vSplit = tileCount(img.getHeight(), maxDim);
        if (img.isCompressed() && (!engine::CanTileCompressed(img.getWidth(), maxDim) ||
                                   !engine::CanTileCompressed(img.getHeight(), maxDim)))
            return nullptr;
        GetLogger()->info(_("Creating tiled texture. Width={}, max={}\n"),
                          img.getWidth(), maxDim);
        tex = std::make_unique<TiledTexture>(device, img, uSplit, vSplit, mipMode);
    }
    else
    {
        GetLogger()->info(_("Creating ordinary texture: {}x{}\n"),
                          img.getWidth(), img.getHeight());
        tex = std::make_unique<ImageTexture>(device, img, addressMode, mipMode);
    }

    for (int v = 0; v < tex->getVTileCount(0); ++v)
    {
        for (int u = 0; u < tex->getUTileCount(0); ++u)
        {
            const auto* tile = tex->getTile(0, u, v).texture;
            if (!tile || !tile->isSampleable())
                return nullptr;
        }
    }
    return tex;
}

namespace
{

void
CopyTile(const Image& img, Image& tile, int x, int y0)
{
    if (img.isCompressed())
    {
        for (int mip = 0; mip < tile.getMipLevelCount(); mip++)
        {
            int blockSize = getCompressedBlockSize(img.getFormat());
            int mipWidth  = std::max(img.getWidth() >> mip, 1);
            int tileMipWidth  = std::max(tile.getWidth() >> mip, 1);
            int tileMipHeight = std::max(tile.getHeight() >> mip, 1);
            int uBlocks = (tileMipWidth + 3) / 4;
            int vBlocks = (tileMipHeight + 3) / 4;
            int destBytesPerRow = uBlocks * blockSize;
            int srcBytesPerRow = (mipWidth + 3) / 4 * blockSize;
            int srcU = (x >> mip) / 4;
            int srcV = (y0 >> mip) / 4;
            int tileOffset = srcV * srcBytesPerRow + srcU * blockSize;

            const std::byte *imgMip = img.getMipLevel(mip);
            std::byte *tileMip = tile.getMipLevel(mip);

            for (int y = 0; y < vBlocks; y++)
            {
                std::memcpy(tileMip + y * destBytesPerRow,
                            imgMip + tileOffset + y * srcBytesPerRow,
                            destBytesPerRow);
            }
        }
    }
    else
    {
        const auto tileWidth = tile.getWidth();
        const auto tileHeight = tile.getHeight();
        const int components = img.getComponents();
        const std::byte* tilePixels = img.getPixels() + y0 * img.getPitch() + x * components;
        for (int y = 0; y < tileHeight; y++)
        {
            std::memcpy(tile.getPixelRow(y),
                        tilePixels + y * img.getPitch(),
                        tileWidth * components);
        }
    }
}

} // end unnamed namespace

int
celestia::engine::GetTextureAnisotropy()
{
    return PreferredTextureAnisotropy;
}

void
celestia::engine::SetTextureAnisotropy(int anisotropy)
{
    PreferredTextureAnisotropy = std::max(anisotropy, 1);
}

Texture::Texture(int _width, int _height, bool _alpha) :
    width(_width),
    height(_height),
    alpha(_alpha)
{
}

int
Texture::getLODCount() const
{
    return 1;
}

int
Texture::getUTileCount(int) const
{
    return 1;
}

int
Texture::getVTileCount(int) const
{
    return 1;
}


int
Texture::getWTileCount(int) const
{
    return 1;
}

void
Texture::setBorderColor(Color)
{
    // no-op
}

int
Texture::getWidth() const
{
    return width;
}

int
Texture::getHeight() const
{
    return height;
}

unsigned int
Texture::getFormatOptions() const
{
    return formatOptions;
}

void
Texture::setFormatOptions(unsigned int opts)
{
    formatOptions = opts;
}

ImageTexture::ImageTexture(gpu::Device& device, const Image& img,
                           AddressMode addressMode,
                           MipMapMode mipMapMode) :
    ImageTexture(device, img, gpu::Sampler{addressMode, addressMode}, mipMapMode)
{
}

ImageTexture::ImageTexture(gpu::Device& device, const Image& img, gpu::Sampler sampler, MipMapMode mipMapMode) :
    Texture(img.getWidth(), img.getHeight(), img.hasSourceAlpha())
{
    auto expansion = prepareDirectUpload(device, img, mipMapMode);
    const auto mipmaps = mipmapsFor(img, mipMapMode);
    if (mipmaps == Mipmaps::None)
        sampler.mipFilter = gpu::Sampler::MipFilter::None;
    sampler.anisotropy = PreferredTextureAnisotropy;
    m_sampler = sampler;
    texture = device.createSampledTexture(SampledTexture::Type::Image2D, sampler);
    if (!texture)
        return;
    texture->upload(expansion.valid() ? expansion.get() : img, mipmaps);
    if (mipmaps == Mipmaps::Generate)
        texture->generateMipmaps();
}

void
ImageTexture::bind(gpu::TextureSlot slot)
{
    texture->bind(slot);
}

TextureTile
ImageTexture::getTile(int lod, int u, int v)
{
    if (lod != 0 || u != 0 || v != 0)
        return {};

    return {texture.get()};
}

void
ImageTexture::setBorderColor(Color borderColor)
{
    texture->setBorderColor(borderColor);
}

TiledTexture::TiledTexture(gpu::Device& device, const Image& img,
                           int _uSplit, int _vSplit,
                           MipMapMode mipMapMode) :
    Texture(img.getWidth(), img.getHeight(), img.hasSourceAlpha()),
    uSplit(std::max(1, _uSplit)),
    vSplit(std::max(1, _vSplit))
{
    const int tileWidth = img.getWidth() / uSplit;
    const int tileHeight = img.getHeight() / vSplit;
    int tileMipLevelCount = 1;
    auto mipmaps = mipMapMode == NoMipMaps ? Mipmaps::None : Mipmaps::Generate;
    if (img.isCompressed() && mipmaps != Mipmaps::None)
    {
        // A compressed tile must start on a whole 4x4 block at every copied level.
        while (tileMipLevelCount < img.getMipLevelCount() &&
               (uSplit == 1 || tileWidth % (4 << tileMipLevelCount) == 0) &&
               (vSplit == 1 || tileHeight % (4 << tileMipLevelCount) == 0))
            ++tileMipLevelCount;
        mipmaps = tileMipLevelCount > 1 ? Mipmaps::Supplied : Mipmaps::None;
    }

    gpu::Sampler sampler{EdgeClamp, EdgeClamp};
    sampler.anisotropy = PreferredTextureAnisotropy;
    if (mipmaps == Mipmaps::None)
        sampler.mipFilter = gpu::Sampler::MipFilter::None;

    // Create a temporary image which we'll use for the tile texels
    std::optional<Image> tile;
    auto x = [&](int u) { return tileSpan(img.getWidth(), uSplit, u); };
    auto y = [&](int v) { return tileSpan(img.getHeight(), vSplit, v); };
    auto expandTile = [&](int index)
    {
        const auto horizontal = x(index % uSplit);
        const auto vertical = y(index / uSplit);
        return img.expandedTileRGBA(horizontal.start, vertical.start, horizontal.length, vertical.length);
    };
    std::future<Image> next;
    if (device.needsRGBAExpansion(img.getFormat(), mipmaps == Mipmaps::Generate))
        next = std::async(std::launch::async, expandTile, 0);

    tiles.reserve(uSplit * vSplit);
    for (int v = 0; v < vSplit; ++v)
    {
        for (int u = 0; u < uSplit; ++u)
        {
            auto& texture = tiles.emplace_back(device.createSampledTexture(SampledTexture::Type::Image2D, sampler));
            if (!texture)
                return;
            if (next.valid())
            {
                // Release this tile before preparing the next during mip generation.
                texture->upload(next.get(), mipmaps);
                const int index = v * uSplit + u + 1;
                if (index < uSplit * vSplit)
                    next = std::async(std::launch::async, expandTile, index);
            }
            else
            {
                const auto horizontal = x(u);
                const auto vertical = y(v);
                if (!tile || tile->getWidth() != horizontal.length || tile->getHeight() != vertical.length)
                    tile.emplace(img.getFormat(), horizontal.length, vertical.length, tileMipLevelCount);
                CopyTile(img, *tile, horizontal.start, vertical.start);
                texture->upload(*tile, mipmaps);
            }
            if (mipmaps == Mipmaps::Generate)
                texture->generateMipmaps();
        }
    }
}

void
TiledTexture::bind(gpu::TextureSlot slot)
{
    // Only individual tiles have a texture, but subsequent sampler edits use this slot.
    slot.select();
}

void
TiledTexture::setBorderColor(Color borderColor)
{
    for (auto& tile : tiles)
        tile->setBorderColor(borderColor);
}

int
TiledTexture::getUTileCount(int /*lod*/) const
{
    return uSplit;
}

int
TiledTexture::getVTileCount(int /*lod*/) const
{
    return vSplit;
}

TextureTile
TiledTexture::getTile(int lod, int u, int v)
{
    if (lod != 0 || u >= uSplit || u < 0 || v >= vSplit || v < 0)
        return {};

    const auto horizontal = tileSpan(getWidth(), uSplit, u);
    const auto vertical = tileSpan(getHeight(), vSplit, v);
    return { tiles[v * uSplit + u].get(), horizontal.offset, vertical.offset, horizontal.scale, vertical.scale };
}

CubeMap::CubeMap(gpu::Device& device, std::span<const Image, 6> faces) :
    Texture(faces[0].getWidth(), faces[0].getHeight())
{
    // Verify that all the faces are square and have the same size
    const Image& firstFace = faces[0];
    std::int32_t width = firstFace.getWidth();
    if (firstFace.getHeight() != width ||
        std::any_of(faces.begin() + 1, faces.end(),
                    [&firstFace](const Image& face)
                    {
                        return face.getWidth() != firstFace.getWidth() ||
                               face.getHeight() != firstFace.getHeight() ||
                               face.getFormat() != firstFace.getFormat() ||
                               face.getMipLevelCount() != firstFace.getMipLevelCount() ||
                               face.isCompressed() != firstFace.isCompressed();
                    }))
    {
        return;
    }

    auto mipmaps = mipmapsFor(firstFace, DefaultMipMaps);
    gpu::Sampler sampler{EdgeClamp, EdgeClamp};
    if (mipmaps == Mipmaps::None)
        sampler.mipFilter = gpu::Sampler::MipFilter::None;
    texture = device.createSampledTexture(SampledTexture::Type::Cube, sampler);
    for (int i = 0; i < 6; ++i)
    {
        auto expansion = prepareDirectUpload(device, faces[i], DefaultMipMaps);
        texture->upload(expansion.valid() ? expansion.get() : faces[i], mipmaps, i);
    }
    if (mipmaps == Mipmaps::Generate)
        texture->generateMipmaps();
}

void
CubeMap::bind(gpu::TextureSlot slot)
{
    if (texture)
        texture->bind(slot);
    else
        SampledTexture::unbind(SampledTexture::Type::Cube, slot);
}

TextureTile CubeMap::getTile(int lod, int u, int v)
{
    if (lod != 0 || u != 0 || v != 0)
        return {};

    return {texture.get()};
}

void CubeMap::setBorderColor(Color borderColor)
{
    if (texture)
        texture->setBorderColor(borderColor);
}

// Helper function for createProcedural; return the normalized
// vector pointing to (s, t) on the specified face.
Eigen::Vector3f
CubeMap::cubeVector(int face, float s, float t)
{
    Eigen::Vector3f v;
    switch (face)
    {
    case 0:
        v = Eigen::Vector3f(1.0f, -t, -s);
        break;
    case 1:
        v = Eigen::Vector3f(-1.0f, -t, s);
        break;
    case 2:
        v = Eigen::Vector3f(s, 1.0f, t);
        break;
    case 3:
        v = Eigen::Vector3f(s, -1.0f, -t);
        break;
    case 4:
        v = Eigen::Vector3f(s, -t, 1.0f);
        break;
    case 5:
        v = Eigen::Vector3f(-s, -t, -1.0f);
        break;
    default:
        assert(false);
        break;
    }

    return v.normalized();
}

std::unique_ptr<Image>
celestia::engine::LoadTextureImage(const std::filesystem::path& filename, const gpu::Device* device,
                                   Texture::MipMapMode mipMode, DDSOptions options)
{
    const auto type = DetermineFileType(filename);
    if (type == ContentType::DDS || type == ContentType::DXT5NormalMap)
    {
        options.requireUncompressed |= device && device->requiresUncompressedTextures();
        options.blockAlignedBC = device && device->supportsBlockAlignedBC();
        options.maxTextureSize = device ? device->maxTextureSize() : SampledTexture::maxSize();
        options.mipmaps = mipMode != Texture::NoMipMaps;
        return LoadDDSImage(filename, std::move(options));
    }
    return Image::load(filename);
}

std::unique_ptr<Texture>
LoadTextureFromFile(gpu::Device& device, const std::filesystem::path& filename,
                    Texture::AddressMode addressMode,
                    Texture::MipMapMode mipMode,
                    Texture::Colorspace colorspace)
{
    // Check for a Celestia texture--these need to be handled specially.
    ContentType contentType = DetermineFileType(filename);

    if (contentType == ContentType::CelestiaTexture)
        return LoadVirtualTexture(filename, colorspace);

    // All other texture types are handled by first loading an image, then
    // creating a texture from that image.
    auto img = engine::LoadTextureImage(filename, &device, mipMode);
    if (img == nullptr)
        return nullptr;

    const bool dxt5NormalMap = contentType == ContentType::DXT5NormalMap;
    if (dxt5NormalMap || colorspace == Texture::LinearColorspace)
        img->forceLinear();

    std::unique_ptr<Texture> tex = CreateTextureFromImage(device, *img, addressMode, mipMode);

    if (tex && dxt5NormalMap)
        tex->setFormatOptions(Texture::DXT5NormalMap);

    return tex;
}

// Load a height map texture from a file and convert it to a normal map.
std::unique_ptr<Texture>
LoadHeightMapFromFile(gpu::Device& device, const std::filesystem::path& filename,
                      float height,
                      Texture::AddressMode addressMode)
{
    auto img = Image::loadPixels(filename);
    if (img == nullptr)
        return nullptr;

    img->forceLinear();

    auto normalMap = img->computeNormalMap(height, addressMode == Texture::Wrap);
    if (normalMap == nullptr)
        return nullptr;

    return CreateTextureFromImage(device, *normalMap, addressMode, Texture::DefaultMipMaps);
}
