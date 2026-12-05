// Copyright (C) 2019-present, Celestia Development Team
//
// Extracted from truetypefont.cpp.
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "fontatlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

#include <celimage/image.h>
#include <celimage/pixelformat.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celutil/flag.h>
#include <celutil/unicode.h>
#include <celcompat/charconv.h>
#include <ft2build.h>
#include FT_FREETYPE_H

// temporary while no fontconfig support
std::filesystem::path
ParseFontName(const std::filesystem::path &filename, int &index, int &size)
{
    // Format with font path/collection index(if any)/font size(if any)
    auto fn = celestia::util::PathToString(filename);
    if (auto ps = fn.rfind(','); ps != std::string::npos)
    {
        if (celestia::compat::from_chars(&fn[ps + 1], &fn[fn.size()], size).ec == std::errc())
        {
            if (auto pi = ps == 0 ? std::string::npos : fn.rfind(',', ps - 1); pi != std::string::npos)
            {
                if (celestia::compat::from_chars(&fn[pi + 1], &fn[ps], index).ec == std::errc())
                    return celestia::util::U8Path(std::string_view(fn).substr(0, pi));
            }
            return celestia::util::U8Path(std::string_view(fn).substr(0, ps));
        }
    }
    return filename;
}

namespace celestia::ttf
{

bool
shapeTextLines(std::string_view input, std::vector<std::u16string>& output)
{
    const auto options = util::ConversionOption::ArabicShaping | util::ConversionOption::BidiReordering;
    for (;;)
    {
        auto split = input.find('\n');
        auto line = split == std::string_view::npos ? input : input.substr(0, split);
        std::u16string unicode, shaped;
        if (!line.empty() &&
            (!util::UTF8StringToUnicodeString(line, unicode) || !util::ApplyBidiAndShaping(unicode, shaped, options)))
            return false;
        output.push_back(std::move(shaped));
        if (split == std::string_view::npos)
            return true;
        input = input.substr(split + 1);
    }
}

namespace
{

template<typename Function>
void eachCharacter(std::u16string_view text, Function function)
{
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        std::uint32_t character = text[i];
        if (character >= 0xd800 && character < 0xe000)
        {
            if (character >= 0xdc00 || i + 1 == text.size() || text[i + 1] < 0xdc00 || text[i + 1] >= 0xe000)
                continue;
            character = 0x10000 + ((character - 0xd800) << 10) + (text[++i] - 0xdc00);
        }
        function(character);
    }
}

struct Glyph
{
    std::uint32_t character{ 0 };
    int ax{ 0 }, ay{ 0 };
    unsigned int bw{ 0 }, bh{ 0 };
    int bl{ 0 }, bt{ 0 };
    float tx{ 0 }, ty{ 0 };
    int x{ 0 }, y{ 0 };
};

} // namespace

struct FontAtlas::Impl
{
    ~Impl()
    {
        if (face != nullptr)
            FT_Done_Face(face);
        if (library != nullptr)
            FT_Done_FreeType(library);
    }

    void add(std::uint32_t character)
    {
        if (indices.contains(character))
            return;
        Glyph glyph;
        if (FT_Load_Char(face, character, FT_LOAD_RENDER) == 0)
        {
            auto* slot = face->glyph;
            glyph = { character, static_cast<int>(slot->advance.x >> 6), static_cast<int>(slot->advance.y >> 6),
                      slot->bitmap.width, slot->bitmap.rows, slot->bitmap_left, slot->bitmap_top, 0, 0 };
        }
        else
            util::GetLogger()->warn("Loading character {:x} failed!\n", character);
        indices.emplace(character, glyphs.size());
        glyphs.push_back(glyph);
        dirty = true;
    }

    const Glyph& get(std::uint32_t character) const
    {
        auto found = indices.find(character);
        if (found != indices.end() && glyphs[found->second].character != 0)
            return glyphs[found->second];
        static constexpr Glyph bad;
        auto fallback = indices.find('?');
        return fallback == indices.end() ? bad : glyphs[fallback->second];
    }

    bool rebuild(std::string& error)
    {
        int width = 0, height = 0, rowWidth = 0, rowHeight = 0;
        for (auto& glyph : glyphs)
        {
            if (glyph.character == 0)
                continue;
            if (glyph.bw + 1 >= static_cast<unsigned int>(maximum) || glyph.bh > static_cast<unsigned int>(maximum))
            {
                error = "A font glyph exceeds the texture size limit.";
                return false;
            }
            if (rowWidth + static_cast<int>(glyph.bw) + 1 >= maximum)
            {
                width = std::max(width, rowWidth);
                height += rowHeight;
                rowWidth = rowHeight = 0;
            }
            glyph.x = rowWidth;
            glyph.y = height;
            rowWidth += glyph.bw + 1;
            rowHeight = std::max(rowHeight, static_cast<int>(glyph.bh));
            if (height + rowHeight > maximum)
            {
                error = "The font atlas exceeds the texture size limit.";
                return false;
            }
        }
        width = std::max(width, rowWidth);
        height += rowHeight;
        if (width <= 0 || height <= 0)
        {
            error = "The font contains no renderable glyphs.";
            return false;
        }
        auto next = std::make_unique<engine::Image>(engine::PixelFormat::Luminance, width, height);
        for (auto& glyph : glyphs)
        {
            if (glyph.character == 0)
                continue;
            if (FT_Load_Char(face, glyph.character, FT_LOAD_RENDER) != 0)
            {
                error = "Could not rasterize a prepared font glyph.";
                return false;
            }
            const auto& bitmap = face->glyph->bitmap;
            if (bitmap.width != 0 && bitmap.rows != 0 && bitmap.pixel_mode != FT_PIXEL_MODE_GRAY)
            {
                error = "Unsupported FreeType font bitmap format.";
                return false;
            }
            for (unsigned int row = 0; row < bitmap.rows; ++row)
                std::memcpy(next->getPixelRow(glyph.y + row) + glyph.x,
                            bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch, bitmap.width);
            glyph.tx = static_cast<float>(glyph.x) / width;
            glyph.ty = static_cast<float>(glyph.y) / height;
        }
        image = std::move(next);
        ++revision;
        dirty = false;
        return true;
    }

    FT_Library library{ nullptr };
    FT_Face face{ nullptr };
    int maximum{ 0 };
    std::vector<Glyph> glyphs;
    std::unordered_map<std::uint32_t, std::size_t> indices;
    std::unique_ptr<engine::Image> image;
    std::uint64_t revision{ 0 };
    bool dirty{ true };
};

FontAtlas::FontAtlas() : m_impl(std::make_unique<Impl>()) {}
FontAtlas::~FontAtlas() = default;

std::unique_ptr<FontAtlas>
FontAtlas::create(const std::filesystem::path& path, int index, int size, int dpi, float scale,
                   int maximum, std::string& error)
{
    error.clear();
    if (index < 0 || size <= 0 || dpi <= 0 || maximum <= 0 || !std::isfinite(scale) || scale <= 0 ||
        static_cast<double>(size) * scale > std::numeric_limits<int>::max() / 64)
    {
        error = "Invalid font face index, size, DPI, scale, or texture limit.";
        return nullptr;
    }
    auto result = std::unique_ptr<FontAtlas>(new FontAtlas());
    auto& impl = *result->m_impl;
    impl.maximum = maximum;
    if (FT_Init_FreeType(&impl.library) != 0 ||
        FT_New_Face(impl.library, util::PathToString(path).c_str(), index, &impl.face) != 0 ||
        !FT_IS_SCALABLE(impl.face) ||
        FT_Set_Char_Size(impl.face, 0, static_cast<int>(size * scale) * 64, dpi, dpi) != 0)
    {
        error = "Could not load a scalable font or set its size: " + util::PathToString(path);
        return nullptr;
    }
    for (std::uint32_t character = 0x20; character <= 0x7e; ++character)
        impl.add(character);
    for (std::uint32_t character = 0x3b1; character <= 0x3cf; ++character)
        impl.add(character);
    if (!impl.rebuild(error))
        return nullptr;
    return result;
}

bool
FontAtlas::prepare(std::u16string_view text, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    eachCharacter(text, [&](std::uint32_t character) { impl.add(character); });
    return !impl.dirty || impl.rebuild(error);
}

bool
FontAtlas::layout(std::u16string_view text, float x, float y, std::vector<GlyphInstance>& instances,
                   std::pair<float, float>& end, std::string& error)
{
    if (!std::isfinite(x) || !std::isfinite(y))
    {
        error = "Invalid font layout origin.";
        return false;
    }
    if (!prepare(text, error))
        return false;
    const auto& impl = *m_impl;
    eachCharacter(text, [&](std::uint32_t character)
    {
        const auto& glyph = impl.get(character);
        if (glyph.bw > 0 && glyph.bh > 0)
        {
            instances.push_back({ { x + glyph.bl, y + glyph.bt - glyph.bh },
                                  { glyph.bw, glyph.bh }, { glyph.tx, glyph.ty },
                                  { static_cast<float>(glyph.bw) / impl.image->getWidth(),
                                    static_cast<float>(glyph.bh) / impl.image->getHeight() } });
        }
        x += glyph.ax;
        y += glyph.ay;
    });
    end = { x, y };
    return true;
}

int
FontAtlas::width(std::u16string_view text) const
{
    int width = 0;
    eachCharacter(text, [&](std::uint32_t character) { width += m_impl->get(character).ax; });
    return width;
}

int FontAtlas::ascent() const { return static_cast<int>(m_impl->face->size->metrics.ascender >> 6); }
int FontAtlas::descent() const { return static_cast<int>(-m_impl->face->size->metrics.descender >> 6); }
const engine::Image& FontAtlas::image() const { return *m_impl->image; }
std::uint64_t FontAtlas::revision() const { return m_impl->revision; }

} // namespace celestia::ttf
