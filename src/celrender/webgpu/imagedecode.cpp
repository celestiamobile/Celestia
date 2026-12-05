// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "engineuploads.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include <bcdec.h>

#include <celimage/image.h>
#include <celimage/pixelformat.h>

namespace celestia::render::webgpu
{

std::unique_ptr<engine::Image>
decompressImage(const engine::Image& source, std::string& error)
{
    error.clear();
    using engine::PixelFormat;
    void (*decode)(const void*, void*, int);
    bool opaque = false;
    switch (source.getFormat())
    {
    case PixelFormat::DXT1:
    case PixelFormat::DXT1_sRGBA: decode = bcdec_bc1; opaque = true; break;
    case PixelFormat::DXT3:
    case PixelFormat::DXT3_sRGBA: decode = bcdec_bc2; break;
    case PixelFormat::DXT5:
    case PixelFormat::DXT5_sRGBA: decode = bcdec_bc3; break;
    case PixelFormat::BC7:
    case PixelFormat::BC7_sRGBA: decode = bcdec_bc7; break;
    default:
        error = "Unsupported WebGPU image decompression format.";
        return nullptr;
    }
    if (!source.isValid() || source.getWidth() <= 0 || source.getHeight() <= 0 ||
        source.getMipLevelCount() <= 0 ||
        static_cast<unsigned int>(source.getMipLevelCount()) >
            std::bit_width(static_cast<unsigned int>(std::max(source.getWidth(), source.getHeight()))))
    {
        error = "Invalid WebGPU compressed image dimensions or mip count.";
        return nullptr;
    }
    auto result = std::make_unique<engine::Image>(PixelFormat::RGBA, source.getWidth(),
                                                  source.getHeight(), source.getMipLevelCount());
    for (int level = 0; level < source.getMipLevelCount(); ++level)
    {
        int width = std::max(1, source.getWidth() >> level);
        int height = std::max(1, source.getHeight() >> level);
        int blocksX = (width + 3) / 4;
        int blocksY = (height + 3) / 4;
        int blockSize = opaque ? 8 : 16;
        if (source.getMipLevelSize(level) != blocksX * blocksY * blockSize)
        {
            error = "Invalid WebGPU compressed image mip data size.";
            return nullptr;
        }
        for (int by = 0; by < blocksY; ++by)
        {
            for (int bx = 0; bx < blocksX; ++bx)
            {
                std::array<std::uint32_t, 16> block;
                decode(source.getMipLevel(level) + (by * blocksX + bx) * blockSize, block.data(), 16);
                if (opaque)
                {
                    auto bytes = std::as_writable_bytes(std::span(block));
                    for (std::size_t offset = 3; offset < bytes.size(); offset += 4)
                        bytes[offset] = std::byte{ 255 };
                }
                for (int y = 0; y < std::min(4, height - by * 4); ++y)
                    std::memcpy(result->getPixelRow(level, by * 4 + y) + bx * 16,
                                block.data() + y * 4, std::min(4, width - bx * 4) * 4);
            }
        }
    }
    return result;
}

} // namespace celestia::render::webgpu
