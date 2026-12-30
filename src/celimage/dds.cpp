// dds.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <algorithm>
#include <memory>

#include <celcompat/byteswap.h>
#include <celengine/glsupport.h>
#include <celutil/logger.h>
#include <celutil/bytes.h>
#include "dds_decompress.h"
#include "imageformats.h"

namespace celestia::engine
{
namespace
{

struct DDPixelFormat
{
    util::LE<std::uint32_t> size;
    util::LE<std::uint32_t> flags;
    util::LE<std::uint32_t> fourCC;
    util::LE<std::uint32_t> bpp;
    util::LE<std::uint32_t> redMask;
    util::LE<std::uint32_t> greenMask;
    util::LE<std::uint32_t> blueMask;
    util::LE<std::uint32_t> alphaMask;
};

struct DDSCaps
{
    util::LE<std::uint32_t> caps;
    util::LE<std::uint32_t> caps2;
    util::LE<std::uint32_t> caps3;
    util::LE<std::uint32_t> caps4;
};

struct DDColorKey
{
    util::LE<std::uint32_t> lowVal;
    util::LE<std::uint32_t> highVal;
};

struct DDSurfaceDesc
{
    util::LE<std::uint32_t> size;
    util::LE<std::uint32_t> flags;
    util::LE<std::uint32_t> height;
    util::LE<std::uint32_t> width;
    util::LE<std::uint32_t> pitch;
    util::LE<std::uint32_t> depth;
    util::LE<std::uint32_t> mipMapLevels;
    util::LE<std::uint32_t> alphaBitDepth;
    util::LE<std::uint32_t> reserved;
    util::LE<std::uint32_t> surface;

    DDColorKey ckDestOverlay;
    DDColorKey ckDestBlt;
    DDColorKey ckSrcOverlay;
    DDColorKey ckSrcBlt;

    DDPixelFormat format;
    DDSCaps caps;

    util::LE<std::uint32_t> textureStage;
};

// DX10 extended header, present when fourCC == "DX10".
struct DDSHeaderDXT10
{
    util::LE<std::uint32_t> dxgiFormat;
    util::LE<std::uint32_t> resourceDimension;
    util::LE<std::uint32_t> miscFlag;
    util::LE<std::uint32_t> arraySize;
    util::LE<std::uint32_t> miscFlags2;
};

// Subset of DXGI_FORMAT values relevant to Celestia.
enum class DXGIFormat : std::uint32_t
{
    BC1_UNORM      = 71,
    BC1_UNORM_SRGB = 72,
    BC2_UNORM      = 74,
    BC2_UNORM_SRGB = 75,
    BC3_UNORM      = 77,
    BC3_UNORM_SRGB = 78,
    BC7_UNORM      = 98,
    BC7_UNORM_SRGB = 99,
};

constexpr std::size_t DDS_MAX_BLOCK_SIZE = 16;

constexpr std::uint32_t FourCC(const char *s)
{
    return static_cast<std::uint32_t>(s[3]) << 24 |
           static_cast<std::uint32_t>(s[2]) << 16 |
           static_cast<std::uint32_t>(s[1]) << 8 |
           static_cast<std::uint32_t>(s[0]);
}

constexpr bool
IsCompressedFormat(PixelFormat format)
{
    return format == PixelFormat::DXT1 ||
           format == PixelFormat::DXT3 ||
           format == PixelFormat::DXT5 ||
           format == PixelFormat::DXT1_sRGBA ||
           format == PixelFormat::DXT3_sRGBA ||
           format == PixelFormat::DXT5_sRGBA ||
           format == PixelFormat::BC7 ||
           format == PixelFormat::BC7_sRGBA;
}

constexpr bool
IsBPTCFormat(PixelFormat format)
{
    return format == PixelFormat::BC7 || format == PixelFormat::BC7_sRGBA;
}

constexpr bool
IsSRGBS3TCFormat(PixelFormat format)
{
    return format == PixelFormat::DXT1_sRGBA ||
           format == PixelFormat::DXT3_sRGBA ||
           format == PixelFormat::DXT5_sRGBA;
}

PixelFormat
GetUncompressedFormat(const DDSurfaceDesc& ddsd)
{
    util::GetLogger()->debug("DDS Format: {:08x}\n", ddsd.format.fourCC.get());
    switch (ddsd.format.bpp.get())
    {
    case 24:
        if (ddsd.format.redMask   == UINT32_C(0x000000ff) &&
            ddsd.format.greenMask == UINT32_C(0x0000ff00) &&
            ddsd.format.blueMask  == UINT32_C(0x00ff0000))
        {
            return PixelFormat::sRGB;
        }

        if (ddsd.format.redMask   == UINT32_C(0x00ff0000) &&
            ddsd.format.greenMask == UINT32_C(0x0000ff00) &&
            ddsd.format.blueMask  == UINT32_C(0x000000ff))
        {
            util::GetLogger()->warn("Uncompressed BGR DDS texture loaded as linear; GL has no sBGR internal format.\n");
            return PixelFormat::BGR;
        }
        break;

    case 32:
        if (ddsd.format.redMask   == UINT32_C(0x00ff0000) &&
            ddsd.format.greenMask == UINT32_C(0x0000ff00) &&
            ddsd.format.blueMask  == UINT32_C(0x000000ff) &&
            ddsd.format.alphaMask == UINT32_C(0xff000000))
        {
            util::GetLogger()->warn("Uncompressed BGRA DDS texture loaded as linear; GL has no sBGRA internal format.\n");
            return PixelFormat::BGRA;
        }

        if (ddsd.format.redMask   == UINT32_C(0x000000ff) &&
            ddsd.format.greenMask == UINT32_C(0x0000ff00) &&
            ddsd.format.blueMask  == UINT32_C(0x00ff0000) &&
            ddsd.format.alphaMask == UINT32_C(0xff000000))
        {
            return PixelFormat::sRGBA;
        }

        break;

    default:
        break;
    }

    return PixelFormat::Invalid;
}

PixelFormat
GetDXT10Format(const DDSHeaderDXT10& dx10)
{
    const auto dxgiFormat = dx10.dxgiFormat.get();
    switch (static_cast<DXGIFormat>(dxgiFormat))
    {
    case DXGIFormat::BC1_UNORM:           return PixelFormat::DXT1;
    case DXGIFormat::BC1_UNORM_SRGB:      return PixelFormat::DXT1_sRGBA;
    case DXGIFormat::BC2_UNORM:           return PixelFormat::DXT3;
    case DXGIFormat::BC2_UNORM_SRGB:      return PixelFormat::DXT3_sRGBA;
    case DXGIFormat::BC3_UNORM:           return PixelFormat::DXT5;
    case DXGIFormat::BC3_UNORM_SRGB:      return PixelFormat::DXT5_sRGBA;
    case DXGIFormat::BC7_UNORM:           return PixelFormat::BC7;
    case DXGIFormat::BC7_UNORM_SRGB:      return PixelFormat::BC7_sRGBA;
    default:
        util::GetLogger()->error("Unsupported DXGI format in DDS DX10 header: {}\n", dxgiFormat);
        return PixelFormat::Invalid;
    }
}

PixelFormat
GetFormat(const DDSurfaceDesc& ddsd)
{
    const auto fourCC = ddsd.format.fourCC.get();
    switch (fourCC)
    {
    case 0:
        return GetUncompressedFormat(ddsd);

    case FourCC("DXT1"):
        return PixelFormat::DXT1_sRGBA;

    case FourCC("DXT3"):
        return PixelFormat::DXT3_sRGBA;

    case FourCC("DXT5"):
        return PixelFormat::DXT5_sRGBA;

    // DX10 extended header is handled by the caller before reaching here.

    default:
        util::GetLogger()->error("Unknown FourCC in DDS file: {:08x}\n", fourCC);
        return PixelFormat::Invalid;
    }
}

constexpr int
DXTBlockSize(PixelFormat format)
{
    return format == PixelFormat::DXT1 || format == PixelFormat::DXT1_sRGBA ? 8 : 16;
}

bool
DecompressLevel(Image& img, int mip, PixelFormat format, std::istream& in)
{
    const auto width = static_cast<std::uint32_t>(std::max(1, img.getWidth() >> mip));
    const auto height = static_cast<std::uint32_t>(std::max(1, img.getHeight() >> mip));
    const int blocksize = DXTBlockSize(format);
    auto* base = img.getMipLevel(mip);
    const auto stride = img.getMipLevelSize(mip) / height;
    std::array<std::uint32_t, 16> pixels;
    std::array<std::uint8_t, DDS_MAX_BLOCK_SIZE> block; // enough to hold DXT1/3/5 blocks
    for (std::uint32_t y = 0; y < height; y += 4)
    {
        for (std::uint32_t x = 0; x < width; x += 4)
        {
            if (!in.read(reinterpret_cast<char*>(block.data()), blocksize)) /* Flawfinder: ignore */
                return false;
            switch (format)
            {
            case PixelFormat::DXT1:
            case PixelFormat::DXT1_sRGBA:
                DecompressBlockDXT1(0, 0, 4, block.data(), true, pixels.data());
                break;
            case PixelFormat::DXT3:
            case PixelFormat::DXT3_sRGBA:
                DecompressBlockDXT3(0, 0, 4, block.data(), false, pixels.data());
                break;
            case PixelFormat::DXT5:
            case PixelFormat::DXT5_sRGBA:
                DecompressBlockDXT5(0, 0, 4, block.data(), false, pixels.data());
                break;
            default:
                assert(0);
                return false;
            }
            if constexpr (std::endian::native == std::endian::big)
            {
                for (auto& pixel : pixels)
                    pixel = compat::byteswap(pixel);
            }
            const auto columns = std::min(4u, width - x);
            for (std::uint32_t row = 0; row < std::min(4u, height - y); ++row)
            {
                const auto* src = pixels.data() + 4 * row;
                auto* dst = base + (y + row) * stride;
                std::memcpy(dst + 4 * x, src, columns * 4);
            }
        }
    }
    return true;
}

bool
CanUploadDXT(bool srgb)
{
    return gl::EXT_texture_compression_s3tc && (!srgb || gl::EXT_texture_compression_s3tc_srgb);
}

} // anonymous namespace

std::unique_ptr<Image>
LoadDDSImage(const std::filesystem::path& filename, DDSOptions options)
{
    std::ifstream in(filename, std::ios::in | std::ios::binary);
    if (!in.good())
    {
        util::GetLogger()->error("Error opening DDS texture file {}.\n", filename);
        return nullptr;
    }

    char header[4];
    if (!in.read(header, sizeof(header)).good() /* Flawfinder: ignore */
        || header[0] != 'D' || header[1] != 'D'
        || header[2] != 'S' || header[3] != ' ')
    {
        util::GetLogger()->error("DDS texture file {} has bad header.\n", filename);
        return nullptr;
    }

    DDSurfaceDesc ddsd;
    if (!in.read(reinterpret_cast<char*>(&ddsd), sizeof(ddsd)).good()) /* Flawfinder: ignore */
    {
        util::GetLogger()->error("DDS file {} has bad surface desc.\n", filename);
        return nullptr;
    }

    auto ddsdWidth = ddsd.width.get();
    auto ddsdHeight = ddsd.height.get();
    if (ddsdWidth == 0 || ddsdWidth > Image::MAX_DIMENSION ||
        ddsdHeight == 0 || ddsdHeight > Image::MAX_DIMENSION)
    {
        util::GetLogger()->error("DDS file {} size out of range.\n", filename);
        return nullptr;
    }

    std::uint32_t mipMapLevels = std::max(ddsd.mipMapLevels.get(), UINT32_C(1));
    std::uint32_t maxMipMapLevels = 1;
    for (std::uint32_t size = std::max(ddsdWidth, ddsdHeight); size > 1; size >>= 1)
        ++maxMipMapLevels;
    if (mipMapLevels > maxMipMapLevels)
    {
        util::GetLogger()->error("DDS file {} has too many mip levels.\n", filename);
        return nullptr;
    }

    PixelFormat format;
    if (ddsd.format.fourCC == FourCC("DX10"))
    {
        DDSHeaderDXT10 dx10;
        if (!in.read(reinterpret_cast<char*>(&dx10), sizeof(dx10)).good()) /* Flawfinder: ignore */
        {
            util::GetLogger()->error("DDS file {} has bad DX10 header.\n", filename);
            return nullptr;
        }

        format = GetDXT10Format(dx10);
    }
    else
    {
        format = GetFormat(ddsd);
    }

    if (format == PixelFormat::Invalid)
    {
        util::GetLogger()->error("Unsupported format for DDS texture file {}.\n", filename);
        return nullptr;
    }

    // Determine the on-disk row layout before selecting a subset of the levels.
    bool packed = false;
    if (format == PixelFormat::BGR || format == PixelFormat::sRGB)
    {
        if ((ddsd.flags.get() & 0x8u) != 0 && ddsdWidth % 4 != 0)
        {
            packed = ddsd.pitch.get() == 3 * ddsdWidth;
        }
        else if (ddsdWidth % 4 != 0 || mipMapLevels > 1)
        {
            std::streamoff packedSize = 0;
            for (std::uint32_t mip = 0; mip < mipMapLevels; ++mip)
                packedSize += 3 * std::max(1u, ddsdWidth >> mip) * std::max(1u, ddsdHeight >> mip);
            const auto start = in.tellg();
            in.seekg(0, std::ios::end);
            packed = in.tellg() - start == packedSize;
            in.seekg(start);
        }
    }

    // Select the first usable authored level before applying the mipmap policy.
    const auto limit = static_cast<std::uint32_t>(std::max(0, options.maxTextureSize));
    if (options.oversize == DDSOversize::ExactSquare && (ddsdWidth != limit || ddsdHeight != limit))
        return nullptr;
    const bool regional = options.oversize == DDSOversize::Regional;
    if (regional && (ddsdWidth > limit || ddsdWidth != ddsdHeight || !std::has_single_bit(ddsdWidth)))
        return nullptr;
    if (options.oversize != DDSOversize::Tile && limit > 0)
    {
        while (std::max(ddsdWidth, ddsdHeight) > limit && mipMapLevels > 1)
        {
            const auto bytes = packed ? 3 * ddsdWidth * ddsdHeight
                                      : Image::dataSize(format, ddsdWidth, ddsdHeight, 1);
            in.seekg(bytes, std::ios::cur);
            ddsdWidth = std::max(1u, ddsdWidth / 2);
            ddsdHeight = std::max(1u, ddsdHeight / 2);
            --mipMapLevels;
            --maxMipMapLevels;
        }
    }
    const bool oversized = limit && std::max(ddsdWidth, ddsdHeight) > limit;
    if (oversized)
    {
        if (options.oversize == DDSOversize::Reject)
            return nullptr;
        options.requireUncompressed |= options.oversize == DDSOversize::Resize;
    }
    if (!CanTileCompressed(ddsdWidth, options.maxTextureSize) ||
        !CanTileCompressed(ddsdHeight, options.maxTextureSize))
        options.requireUncompressed = true;

    // WebGPU requires whole blocks at the base level, even for single-tile textures.
    if (options.blockAlignedBC && (ddsdWidth % 4 != 0 || ddsdHeight % 4 != 0))
        options.requireUncompressed = true;

    // BC7 must be uploaded as-is to the GPU; there is no software fallback.
    if (IsBPTCFormat(format) && (options.requireUncompressed || (!options.blockAlignedBC && !gl::ARB_texture_compression_bptc)))
    {
        util::GetLogger()->error("DDS texture {} requires native BC7 upload support for its dimensions.\n", filename);
        return nullptr;
    }
    const bool decompress = IsCompressedFormat(format) && !IsBPTCFormat(format) &&
                            (options.requireUncompressed || (!options.blockAlignedBC && !CanUploadDXT(IsSRGBS3TCFormat(format))));
    const auto output = decompress ? (IsSRGBS3TCFormat(format) ? PixelFormat::sRGBA : PixelFormat::RGBA) : format;
    // Ordinary uploads use complete chains. Raw decodes and regional tiles
    // retain authored prefixes; uncompressed oversized tiles regenerate theirs.
    if (!options.mipmaps || (oversized && !IsCompressedFormat(output)) ||
        (!regional && !oversized && limit && mipMapLevels != maxMipMapLevels))
        mipMapLevels = 1;

    const auto storage = IsCompressedFormat(output) ? output : PixelFormat::RGBA;
    const auto reservedLevels = options.completeMipChain || (regional && mipMapLevels > 1) ? maxMipMapLevels : mipMapLevels;
    if (options.reserve && !options.reserve(Image::dataSize(storage, ddsdWidth, ddsdHeight, reservedLevels) + 1))
        return nullptr;
    auto img = std::make_unique<Image>(output, ddsdWidth, ddsdHeight, mipMapLevels);
    bool completeBase = false;
    if (decompress)
    {
        // BC1's transparent selector is sampled, but native BC1 does not enable material blending.
        img->setSourceAlpha(DXTBlockSize(format) != 8);
        for (int mip = 0; mip < img->getMipLevelCount(); ++mip)
        {
            if (!DecompressLevel(*img, mip, format, in))
            {
                completeBase = mip > 0;
                break;
            }
        }
    }
    else if (packed)
    {
        for (int mip = 0; mip < img->getMipLevelCount() && in; ++mip)
        {
            const int rows = std::max(1, img->getHeight() >> mip);
            const int bytes = 3 * std::max(1, img->getWidth() >> mip);
            const int stride = img->getMipLevelSize(mip) / rows;
            auto* dst = reinterpret_cast<char*>(img->getMipLevel(mip));
            for (int y = 0; y < rows && in; ++y)
                in.read(dst + y * stride, bytes);
        }
    }
    else
    {
        const auto bytes = Image::dataSize(format, ddsdWidth, ddsdHeight, mipMapLevels);
        in.read(reinterpret_cast<char*>(img->getPixels()), bytes); /* Flawfinder: ignore */
        if (!in)
            completeBase = IsCompressedFormat(format) && in.gcount() >= img->getMipLevelSize(0);
    }
    if (!in)
    {
        // Some DDS writers omit the last small blocks. Keep only the intact base.
        if (completeBase && in.eof() && !in.bad())
        {
            img->discardMipmaps();
            return img;
        }
        util::GetLogger()->error("Failed reading data from DDS texture file {}.\n", filename);
        return nullptr;
    }

    return img;
}

} // namespace celestia::engine
