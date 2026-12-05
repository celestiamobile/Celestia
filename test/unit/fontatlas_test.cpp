// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <doctest.h>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include <celimage/image.h>
#include <celttf/fontatlas.h>

namespace
{

auto fontPath()
{
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "fonts/NotoSans-Regular.ttf";
}

std::vector<std::byte> bitmap(const celestia::ttf::FontAtlas& atlas, const celestia::ttf::GlyphInstance& glyph)
{
    const auto& image = atlas.image();
    int x = std::lround(glyph.texCoord.x() * image.getWidth());
    int y = std::lround(glyph.texCoord.y() * image.getHeight());
    std::vector<std::byte> result;
    for (int row = 0; row < glyph.size.y(); ++row)
        for (int column = 0; column < glyph.size.x(); ++column)
            result.push_back(image.getPixels()[(y + row) * image.getPitch() + x + column]);
    return result;
}

} // namespace

TEST_CASE("Shared font atlas preserves glyphs through repacking and measures UTF16 like rendering")
{
    int index = 0, size = 12;
    CHECK(ParseFontName("collection.ttc,2,15", index, size) == "collection.ttc");
    CHECK(index == 2);
    CHECK(size == 15);
    std::string error;
    auto atlas = celestia::ttf::FontAtlas::create(fontPath(), 0, 12, 96, 1, 256, error);
    INFO(error);
    REQUIRE(atlas != nullptr);
    std::vector<celestia::ttf::GlyphInstance> glyphs;
    std::pair<float, float> end;
    REQUIRE(atlas->layout(u"A", 0, 0, glyphs, end, error));
    REQUIRE(glyphs.size() == 1);
    auto reference = bitmap(*atlas, glyphs.front());
    auto revision = atlas->revision();
    const auto* text = u"A\u0394\u03a9\U0001d6a8B";
    glyphs.clear();
    REQUIRE(atlas->layout(text, 3, 10, glyphs, end, error));
    CHECK(atlas->revision() > revision);
    CHECK(end.first == 3 + atlas->width(text));
    CHECK(end.second == 10);
    CHECK(bitmap(*atlas, glyphs.front()) == reference);
    for (const auto& glyph : glyphs)
    {
        CHECK(glyph.texCoord.minCoeff() >= 0);
        CHECK((glyph.texCoord + glyph.texSize).maxCoeff() <= 1);
    }
    std::u16string invalid{ u'A', 0xd800, u'B', 0xdc00 };
    glyphs.clear();
    REQUIRE(atlas->layout(invalid, 0, 0, glyphs, end, error));
    CHECK(glyphs.size() == 2);
    CHECK(end.first == atlas->width(u"AB"));
}

TEST_CASE("Shared font atlas reports capacity failures consistently and preserves the last valid image")
{
    std::string error;
    auto atlas = celestia::ttf::FontAtlas::create(fontPath(), 0, 12, 96, 1, 256, error);
    REQUIRE(atlas != nullptr);
    auto revision = atlas->revision();
    std::u16string extra;
    for (char16_t character = 0x4e00; character < 0x5200; ++character)
        extra.push_back(character);
    CHECK_FALSE(atlas->prepare(extra, error));
    CHECK_FALSE(error.empty());
    CHECK(atlas->revision() == revision);
    CHECK_FALSE(atlas->prepare(u"A", error));
    CHECK_FALSE(error.empty());
    CHECK(celestia::ttf::FontAtlas::create(fontPath(), 0, 12, 96, 1, 8, error) == nullptr);
    CHECK_FALSE(error.empty());
}

TEST_CASE("Shared text shaping preserves line breaks and rejects malformed UTF8")
{
    std::vector<std::u16string> lines;
    REQUIRE(celestia::ttf::shapeTextLines("Earth\n\nMars\n", lines));
    CHECK((lines == std::vector<std::u16string>{ u"Earth", u"", u"Mars", u"" }));
    lines.clear();
    CHECK_FALSE(celestia::ttf::shapeTextLines("\xff", lines));
}
