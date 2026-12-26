// imageformats.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <bit>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>

#include <celimage/image.h>

namespace celestia::engine
{

std::unique_ptr<Image> LoadJPEGImage(const std::filesystem::path& filename);
std::unique_ptr<Image> LoadBMPImage(const std::filesystem::path& filename);
std::unique_ptr<Image> LoadPNGImage(const std::filesystem::path& filename);
std::unique_ptr<Image> LoadPNGImage(std::span<const unsigned char>, const std::filesystem::path&);
std::unique_ptr<Image> LoadJPEGImage(std::span<const unsigned char>, const std::filesystem::path&);

// Sphere patches subdivide by powers of two. Compressed tiles must also
// start on whole 4x4 blocks.
inline int TextureTileCount(int size, int limit)
{
    return limit > 0 ? static_cast<int>(std::bit_ceil(static_cast<unsigned>(1 + (size - 1) / limit))) : 1;
}

inline bool CanTileCompressed(int size, int limit)
{
    const int count = TextureTileCount(size, limit);
    return count == 1 || size % (4 * count) == 0;
}

enum class DDSOversize { Tile, Resize, Reject, Regional, ExactSquare };

struct DDSOptions
{
    bool requireUncompressed{ false };
    bool blockAlignedBC{ false };
    int maxTextureSize{ 0 };
    DDSOversize oversize{ DDSOversize::Tile };
    bool mipmaps{ true };
    bool completeMipChain{ false };
    // Called once before allocation, allowing for RGB expansion during upload preparation.
    std::function<bool(std::size_t bytes)> reserve{};
};
std::unique_ptr<Image> LoadDDSImage(const std::filesystem::path& filename, DDSOptions = {});
#ifdef USE_LIBAVIF
std::unique_ptr<Image> LoadAVIFImage(const std::filesystem::path& filename);
#endif

bool SaveJPEGImage(const std::filesystem::path& filename, const Image& image);
bool SavePNGImage(const std::filesystem::path& filename, const Image& image, bool preserveAlpha);

} // namespace celestia::engine
