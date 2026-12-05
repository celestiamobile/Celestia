// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "virtualtexturelayout.h"

#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <system_error>

#include <fmt/format.h>

#include <celutil/fsutils.h>
#include <celutil/parser.h>
#include <celutil/tokenizer.h>

namespace celestia::engine
{

std::optional<VirtualTextureDescriptor>
VirtualTextureDescriptor::load(const std::filesystem::path& filename, std::string& error)
{
    error.clear();
    std::ifstream input(filename);
    if (!input.good())
    {
        error = "Error opening virtual texture file: " + filename.string();
        return std::nullopt;
    }
    util::Tokenizer tokenizer(input);
    util::Parser parser(&tokenizer);
    tokenizer.nextToken();
    if (tokenizer.getNameValue() != "VirtualTexture")
    {
        error = "Expected VirtualTexture descriptor.";
        return std::nullopt;
    }
    const auto value = parser.readValue();
    const auto* parameters = value.getHash();
    if (parameters == nullptr)
    {
        error = "Error parsing virtual texture.";
        return std::nullopt;
    }
    const auto* directory = parameters->getString("ImageDirectory");
    if (directory == nullptr)
    {
        error = "ImageDirectory missing in virtual texture.";
        return std::nullopt;
    }
    auto split = parameters->getNumber<double>("BaseSplit");
    constexpr auto maxSplit = std::numeric_limits<int>::digits - MaxResolutionLevels - 1;
    if (!split.has_value() || !std::isfinite(*split) ||
        *split < 0 || *split > maxSplit || *split != std::floor(*split))
    {
        error = "BaseSplit in virtual texture missing or has bad value.";
        return std::nullopt;
    }
    auto size = parameters->getNumber<double>("TileSize");
    if (!size.has_value() || !std::isfinite(*size) || *size < 64 ||
        *size > (std::numeric_limits<int>::max() >> (static_cast<unsigned int>(*split) + 1)) ||
        *size != std::floor(*size) || !std::has_single_bit(static_cast<unsigned int>(*size)))
    {
        error = "Virtual texture tile size must be a power of two >= 64 within the texture dimension range.";
        return std::nullopt;
    }
    VirtualTextureDescriptor result;
    result.directory = std::filesystem::path(*directory);
    if (result.directory.is_relative())
        result.directory = filename.parent_path() / result.directory;
    result.baseSplit = static_cast<unsigned int>(*split);
    result.tileSize = static_cast<unsigned int>(*size);
    if (const auto* prefix = parameters->getString("TilePrefix"); prefix != nullptr)
        result.prefix = *prefix;
    if (const auto* type = parameters->getString("TileType"); type != nullptr)
        result.type = *type;
    return result;
}

bool VirtualTileAddress::valid() const
{
    return level < std::numeric_limits<unsigned int>::digits - 1 &&
           u < (2u << level) && v < (1u << level);
}

VirtualTileAddress VirtualTileAddress::parent() const
{
    return level == 0 ? *this : VirtualTileAddress{ level - 1, u >> 1, v >> 1 };
}

std::array<float, 4>
VirtualTileAddress::transformFrom(VirtualTileAddress descendant) const
{
    assert(valid() && descendant.valid() && descendant.level >= level);
    auto difference = descendant.level - level;
    assert((descendant.u >> difference) == u && (descendant.v >> difference) == v);
    float scale = std::ldexp(1.0f, -static_cast<int>(difference));
    auto mask = (1u << difference) - 1;
    return { scale, scale, (descendant.u & mask) * scale, (descendant.v & mask) * scale };
}

bool
VirtualTextureLayout::scan(const VirtualTextureDescriptor& descriptor, std::string& error)
{
    error.clear();
    m_tiles.clear();
    m_levels = 1;
    if (descriptor.baseSplit >
        std::numeric_limits<int>::digits - VirtualTextureDescriptor::MaxResolutionLevels - 1)
    {
        error = "Invalid virtual texture base split.";
        return false;
    }
    for (unsigned int diskLevel = 0; diskLevel < VirtualTextureDescriptor::MaxResolutionLevels; ++diskLevel)
    {
        auto directory = descriptor.directory / fmt::format("level{}", diskLevel);
        std::error_code ec;
        if (!std::filesystem::is_directory(directory, ec))
        {
            if (ec && ec != std::errc::no_such_file_or_directory)
            {
                error = directory.string() + ": " + ec.message();
                return false;
            }
            continue;
        }
        auto level = descriptor.baseSplit + diskLevel;
        m_levels = level + 1;
        std::filesystem::directory_iterator entries(directory, ec);
        if (ec)
        {
            error = directory.string() + ": " + ec.message();
            return false;
        }
        for (auto end = std::filesystem::directory_iterator(); entries != end; entries.increment(ec))
        {
            if (ec)
                break;
            bool regular = entries->is_regular_file(ec);
            if (ec)
                break;
            if (!regular)
                continue;
            auto name = util::PathToString(entries->path().filename());
            int u = -1;
            int v = -1;
            if (!name.starts_with(descriptor.prefix) ||
                std::sscanf(name.c_str() + descriptor.prefix.size(), "%d_%d.", &u, &v) != 2 ||
                u < 0 || v < 0)
                continue;
            VirtualTileAddress address{ level, static_cast<unsigned int>(u), static_cast<unsigned int>(v) };
            if (address.valid())
            {
                // Match the descriptor's extension, as the legacy loader does when opening a tile.
                m_tiles.emplace(address, directory / fmt::format("{}{}_{}.{}",
                    descriptor.prefix, u, v, descriptor.type));
            }
        }
        if (ec)
        {
            error = directory.string() + ": " + ec.message();
            return false;
        }
    }
    return true;
}

std::optional<VirtualTileAddress>
VirtualTextureLayout::ancestor(VirtualTileAddress address) const
{
    if (!address.valid() || address.level >= m_levels)
        return std::nullopt;
    for (;; address = address.parent())
    {
        if (m_tiles.contains(address))
            return address;
        if (address.level == 0)
            return std::nullopt;
    }
}

} // namespace celestia::engine
