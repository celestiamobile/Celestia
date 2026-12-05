// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <compare>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace celestia::engine
{

struct VirtualTextureDescriptor
{
    static constexpr unsigned int MaxResolutionLevels = 13;
    std::filesystem::path directory;
    unsigned int baseSplit{ 0 };
    unsigned int tileSize{ 0 };
    std::string prefix{ "tx_" };
    std::string type{ "dds" };

    static std::optional<VirtualTextureDescriptor> load(const std::filesystem::path&, std::string& error);
};

struct VirtualTileAddress
{
    unsigned int level{ 0 };
    unsigned int u{ 0 };
    unsigned int v{ 0 };
    auto operator<=>(const VirtualTileAddress&) const = default;

    bool valid() const;
    VirtualTileAddress parent() const;
    std::array<float, 4> transformFrom(VirtualTileAddress descendant) const;
};

class VirtualTextureLayout
{
public:
    bool scan(const VirtualTextureDescriptor&, std::string& error);
    const std::map<VirtualTileAddress, std::filesystem::path>& tiles() const { return m_tiles; }
    unsigned int levels() const { return m_levels; }
    std::optional<VirtualTileAddress> ancestor(VirtualTileAddress) const;

private:
    std::map<VirtualTileAddress, std::filesystem::path> m_tiles;
    unsigned int m_levels{ 1 };
};

} // namespace celestia::engine
