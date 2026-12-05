#pragma once

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace celestia::font
{

enum class Direction
{
    Auto,
    LeftToRight,
    RightToLeft
};

struct Request
{
    // An empty path selects the platform's default UI family.
    std::filesystem::path path;
    int                   collectionIndex{ 0 };
    float                 pixelSize{ 12.0f };
    bool                  bold{ false };
    std::string           locale;
    Direction             direction{ Direction::Auto };
};

struct Face
{
    virtual ~Face() = default;
};

struct Glyph
{
    // Providers must intern faces within a session. Retaining a face retains
    // the native font, including its variations, for as long as it is needed.
    std::shared_ptr<const Face> face;
    std::uint32_t               index;
    float                       x;
    float                       y;
};

struct Layout
{
    std::vector<Glyph> glyphs;
    float              advance{ 0.0f };
};

struct Metrics
{
    float ascent{ 0.0f };
    float descent{ 0.0f };
};

struct Bitmap
{
    int width{ 0 };
    int height{ 0 };
    int left{ 0 };
    int top{ 0 };
    // Tightly packed, top-to-bottom, 8-bit coverage. Color glyphs are masks.
    std::vector<std::uint8_t> alpha;
};

class Session
{
public:
    virtual ~Session()              = default;
    virtual Metrics metrics() const = 0;
    // Input is logical UTF-16. The provider owns bidi, shaping and fallback.
    // Positions are absolute from the line's left baseline; x right, y up.
    virtual bool shape(std::u16string_view text, Layout &output) = 0;
    // One batch for uncached glyphs; bitmap bearings use the same coordinates.
    // Return false on failure, never an empty success for unrenderable text.
    virtual bool rasterize(std::span<const Glyph> glyphs, std::vector<Bitmap> &output) = 0;
};

class Provider
{
public:
    virtual ~Provider()                                      = default;
    virtual std::unique_ptr<Session> create(const Request &) = 0;
};

// CPU-only cache shared by measurement and drawing. The request (including
// locale, direction and pixel size) is immutable for a session.
class Font
{
public:
    explicit Font(std::unique_ptr<Session> session) : m_session(std::move(session))
    {
        m_index.reserve(MaxLayouts + 1);
    }

    Session &session() const
    {
        return *m_session;
    }

    std::shared_ptr<const Layout> layout(std::u16string_view text)
    {
        if (!m_layouts.empty() && m_layouts.front().text == text)
            return m_layouts.front().layout;
        if (auto found = m_index.find(text); found != m_index.end())
        {
            m_layouts.splice(m_layouts.begin(), m_layouts, found->second);
            return m_layouts.front().layout;
        }

        auto result = std::make_shared<Layout>();
        if (!m_session->shape(text, *result) || !std::isfinite(result->advance)
            || result->advance < 0.0f
            || result->advance >= static_cast<float>(std::numeric_limits<int>::max()))
            return nullptr;
        for (const auto &glyph : result->glyphs)
        {
            if (!glyph.face || !std::isfinite(glyph.x) || !std::isfinite(glyph.y))
                return nullptr;
        }

        if (text.size() <= MaxTextUnits && result->glyphs.size() <= MaxGlyphsPerLayout)
        {
            m_layouts.push_front({ std::u16string(text), result });
            m_index.emplace(m_layouts.front().text, m_layouts.begin());
            if (m_layouts.size() > MaxLayouts)
            {
                m_index.erase(m_layouts.back().text);
                m_layouts.pop_back();
            }
        }
        return result;
    }

private:
    static constexpr std::size_t MaxLayouts         = 256;
    static constexpr std::size_t MaxTextUnits       = 1024;
    static constexpr std::size_t MaxGlyphsPerLayout = 2048;
    struct Entry
    {
        std::u16string                text;
        std::shared_ptr<const Layout> layout;
    };
    std::unique_ptr<Session> m_session;
    std::list<Entry>         m_layouts;
    // Views refer to immutable strings in stable list nodes.
    std::unordered_map<std::u16string_view, std::list<Entry>::iterator> m_index;
};

} // namespace celestia::font
