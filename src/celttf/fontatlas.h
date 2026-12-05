// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Eigen/Core>

std::filesystem::path ParseFontName(const std::filesystem::path&, int& index, int& size);

namespace celestia::engine { class Image; }

namespace celestia::ttf
{

inline constexpr int DefaultFontSize = 12;

bool shapeTextLines(std::string_view, std::vector<std::u16string>&);

struct GlyphInstance
{
    Eigen::Vector2f position;
    Eigen::Vector2f size;
    Eigen::Vector2f texCoord;
    Eigen::Vector2f texSize;
};

class FontAtlas
{
public:
    static std::unique_ptr<FontAtlas> create(const std::filesystem::path&, int index, int size,
                                              int dpi, float scale, int maxTextureSize, std::string& error);
    ~FontAtlas();
    FontAtlas(const FontAtlas&) = delete;
    FontAtlas& operator=(const FontAtlas&) = delete;

    bool prepare(std::u16string_view, std::string& error);
    bool layout(std::u16string_view, float x, float y, std::vector<GlyphInstance>&,
                std::pair<float, float>& end, std::string& error);
    // Prepare the text before measuring; layout prepares it automatically.
    int width(std::u16string_view) const;
    int ascent() const;
    int descent() const;
    const engine::Image& image() const;
    std::uint64_t revision() const;

private:
    FontAtlas();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::ttf
