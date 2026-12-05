#include <celttf/fontprovider.h>
#include <doctest.h>
#include <limits>
#include <memory>
#include <string>

namespace
{

namespace font = celestia::font;

struct TestSession final : font::Session
{
    font::Metrics metrics() const override
    {
        return { 12.0f, 4.0f };
    }
    bool shape(std::u16string_view text, font::Layout &output) override
    {
        ++calls;
        input  = text;
        output = result;
        return succeeds;
    }
    bool rasterize(std::span<const font::Glyph>, std::vector<font::Bitmap> &) override
    {
        return false;
    }
    int            calls{ 0 };
    bool           succeeds{ true };
    std::u16string input;
    font::Layout   result{ { { std::make_shared<font::Face>(), 1, 0.0f, 0.0f } }, 7.5f };
};

} // namespace

TEST_CASE("Platform font layout preserves logical UTF-16 and positioned fallback faces")
{
    auto  session  = std::make_unique<TestSession>();
    auto *native   = session.get();
    auto  fallback = std::make_shared<font::Face>();
    native->result.glyphs.push_back({ fallback, 1, 2.25f, -3.5f });
    font::Font           font(std::move(session));
    const std::u16string text
        = u"abc \u0627\u0644\u0639\u0631\u0628\u064a\u0629 e\u0301 \U0001f600";
    auto measured = font.layout(text);
    auto drawn    = font.layout(text);
    REQUIRE(measured);
    CHECK(measured == drawn);
    CHECK(native->calls == 1);
    CHECK(native->input == text);
    CHECK(measured->advance == 7.5f);
    REQUIRE(measured->glyphs.size() == 2);
    CHECK(measured->glyphs[0].face != measured->glyphs[1].face);
    CHECK(measured->glyphs[1].index == 1);
    CHECK(measured->glyphs[1].x == 2.25f);
    CHECK(measured->glyphs[1].y == -3.5f);
}

TEST_CASE("Platform font caches are session scoped and bounded by recent use")
{
    auto       session = std::make_unique<TestSession>();
    auto      *native  = session.get();
    font::Font font(std::move(session));
    auto       first = font.layout(u"first");
    for (int i = 0; i < 255; ++i) REQUIRE(font.layout(std::u16string(1, static_cast<char16_t>(i))));
    CHECK(font.layout(u"first") == first);
    REQUIRE(font.layout(u"new"));
    CHECK(font.layout(u"first") == first);
    int before = native->calls;
    REQUIRE(font.layout(std::u16string(1, u'\0')));
    CHECK(native->calls == before + 1);

    font::Font other(std::make_unique<TestSession>());
    CHECK(other.layout(u"first") != first);
    CHECK(other.layout(u"first")->glyphs[0].face != first->glyphs[0].face);
}

TEST_CASE("Platform font does not cache failed or invalid shaping results")
{
    auto       session = std::make_unique<TestSession>();
    auto      *native  = session.get();
    font::Font font(std::move(session));
    native->succeeds = false;
    CHECK_FALSE(font.layout(u"text"));
    native->succeeds = true;
    SUBCASE("nonfinite advance")
    {
        native->result.advance = std::numeric_limits<float>::infinity();
    }
    SUBCASE("negative advance")
    {
        native->result.advance = -1.0f;
    }
    SUBCASE("overflowing width")
    {
        native->result.advance = static_cast<float>(std::numeric_limits<int>::max());
    }
    SUBCASE("nonfinite position")
    {
        native->result.glyphs[0].x = std::numeric_limits<float>::quiet_NaN();
    }
    SUBCASE("missing native font")
    {
        native->result.glyphs[0].face.reset();
    }
    CHECK_FALSE(font.layout(u"text"));
    CHECK(native->calls == 2);
    native->result = {};
    REQUIRE(font.layout(u"text"));
    CHECK(native->calls == 3);
}

TEST_CASE("Platform font cache keys preserve embedded nulls through eviction and reinsertion")
{
    auto       session = std::make_unique<TestSession>();
    auto      *native  = session.get();
    font::Font font(std::move(session));
    const std::u16string first{u'a', u'\0', u'b'};
    const std::u16string second{u'a', u'\0', u'c'};
    auto retained = font.layout(first);
    auto sibling = font.layout(second);
    REQUIRE(retained);
    REQUIRE(sibling);
    CHECK(retained != sibling);
    CHECK(font.layout(first) == retained);
    for (int i = 0; i < 256; ++i)
        REQUIRE(font.layout(std::u16string(1, static_cast<char16_t>(i))));
    int before = native->calls;
    auto reinserted = font.layout(first);
    REQUIRE(reinserted);
    CHECK(reinserted != retained);
    CHECK(native->calls == before + 1);
    CHECK(font.layout(first) == reinserted);
    CHECK(retained->advance == reinserted->advance);
}

TEST_CASE("Platform font layouts retain faces after cache eviction and font destruction")
{
    std::shared_ptr<const font::Layout> retained;
    std::weak_ptr<const font::Face>     face;
    {
        font::Font font(std::make_unique<TestSession>());
        retained = font.layout(u"retained");
        face     = retained->glyphs[0].face;
    }
    CHECK_FALSE(face.expired());
    retained.reset();
    CHECK(face.expired());
}
