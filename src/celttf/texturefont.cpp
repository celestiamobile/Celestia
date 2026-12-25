// texturefont.cpp
//
// Copyright (C) 2019-2022, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "texturefont.h"
#include "fontprovider.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <limits>
#include <unordered_map>
#include <vector>

#include <boost/container_hash/hash.hpp>

#include <celengine/glsupport.h>
#include <celengine/render.h>
#include <celengine/texture.h>
#include <celimage/image.h>
#include <celrender/buffer.h>
#include <celrender/vertexobject.h>
#include <celutil/classops.h>
#include <celutil/color.h>
#include <celutil/fsutils.h>
#include <celutil/includeicu.h>
#include <celutil/logger.h>
#include <celutil/uniquedel.h>
#include <celutil/utf8.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#define DUMP_TEXTURE 0

#include "fontcache.h"

using celestia::engine::Image;
using celestia::engine::PixelFormat;
using celestia::util::GetLogger;

namespace celestia::ttf
{
namespace
{

using UniqueFTFace = util::UniquePtrDel<std::pointer_traits<FT_Face>::element_type, &FT_Done_Face>;

struct Glyph
{
    FT_ULong ch;

    int ax; // advance x
    int ay; // advance y

    unsigned int bw; // bitmap width
    unsigned int bh; // bitmap height

    int bl; // bitmap left offset relative to cursor
    int bt; // bitmap top offset relative to cursor

    float tx; // x offset of glyph in texture coordinates
    float ty; // y offset of glyph in texture coordinates
};

struct UnicodeBlock
{
    FT_ULong first;
    FT_ULong last;
};

struct FontDescriptor
{
    float size{ 0.0f };
    float scale{ 1.0f };
    FT_UInt screenDpi{ 96 };
    std::filesystem::path path;
    unsigned int index{ 0 };
    bool bold{ false };
};

struct FontMetrics
{
    int maxAscent{ 0 };
    int maxDescent{ 0 };
};

constexpr Glyph g_badGlyph = { 0, 0, 0, 0, 0, 0, 0, 0.0f, 0.0f };
constexpr auto INVALID_POS = static_cast<std::size_t>(-1);

struct PlatformGlyphKey
{
    std::shared_ptr<const celestia::font::Face> face;
    std::uint32_t index;
    bool operator==(const PlatformGlyphKey&) const = default;
};

struct PlatformGlyphView
{
    const celestia::font::Face* face;
    std::uint32_t index;
};

struct PlatformGlyphSlot
{
    PlatformGlyphView key{};
    const Glyph* glyph{nullptr};
};

struct PlatformGlyphHash
{
    using is_transparent = void;

    std::size_t operator()(const PlatformGlyphKey& key) const
    {
        return (*this)(PlatformGlyphView{key.face.get(), key.index});
    }

    std::size_t operator()(PlatformGlyphView key) const
    {
        std::size_t seed = std::hash<const void*>{}(key.face);
        boost::hash_combine(seed, key.index);
        return seed;
    }
};

struct PlatformGlyphEqual
{
    using is_transparent = void;

    bool operator()(const PlatformGlyphKey& left, const PlatformGlyphKey& right) const
    {
        return left == right;
    }
    bool operator()(PlatformGlyphView left, const PlatformGlyphKey& right) const
    {
        return left.face == right.face.get() && left.index == right.index;
    }
    bool operator()(const PlatformGlyphKey& left, PlatformGlyphView right) const
    {
        return (*this)(right, left);
    }
};

struct PlatformFontData
{
    PlatformFontData(std::shared_ptr<celestia::font::Provider> p,
                     std::unique_ptr<celestia::font::Session> session) :
        provider(std::move(p)),
        font(std::move(session))
    {
    }

    std::shared_ptr<celestia::font::Provider> provider;
    celestia::font::Font font;
    std::unordered_map<PlatformGlyphKey, Glyph, PlatformGlyphHash, PlatformGlyphEqual> glyphs;
    std::vector<const Glyph*> cachedGlyphs;
    std::array<PlatformGlyphSlot, 256> glyphLookup{};
    int atlasX{1};
    int atlasY{1};
    int atlasRowHeight{0};
};

struct StreamInfo : private util::NoMove
{
    FT_StreamRec stream;
    std::ifstream in;
};

FT_F26Dot6
scaledCharSize(float size, float scale)
{
    const auto value = size * scale * 64.0f;
    if (value >= 1.0f && value < static_cast<float>(std::numeric_limits<FT_F26Dot6>::max()))
        return static_cast<FT_F26Dot6>(value);
    return 0;
}

unsigned long
readFunc(FT_Stream stream,
         unsigned long offset,
         unsigned char* buffer,
         unsigned long count)
{
    auto in = reinterpret_cast<std::ifstream*>(stream->descriptor.pointer);
    in->clear();
    in->seekg(offset, std::ios_base::beg);
    if (count == 0)
        return *in ? 0 : 1;
    in->read(reinterpret_cast<char*>(buffer), count);
    return static_cast<unsigned long>(in->gcount());
}

void
closeFunc(FT_Stream stream)
{
    auto in = reinterpret_cast<std::ifstream*>(stream->descriptor.pointer);
    in->close();
}

std::pair<UniqueFTFace, std::unique_ptr<StreamInfo>>
LoadFontFace(FT_Library ft, const std::filesystem::path &path, unsigned int index, FT_F26Dot6 size, FT_UInt dpi)
{
    // FreeType does not provide a convenience method for opening a FT_Face
    // from a wchar_t path (as used on Windows). To ensure that we can load
    // the file regardless of the user's codepage, implement a loader around
    // ifstream, which handles all path types.

    auto streamInfo = std::make_unique<StreamInfo>();
    std::memset(&streamInfo->stream, 0, sizeof(streamInfo->stream));
    streamInfo->in.open(path, std::ios_base::in | std::ios_base::binary);
    if (!streamInfo->in)
    {
        GetLogger()->error("Could not open font file: {}\n", path);
        return {};
    }

    streamInfo->stream.base = nullptr;
    streamInfo->in.seekg(0, std::ios_base::end);
    streamInfo->stream.size = static_cast<unsigned long>(streamInfo->in.tellg());
    streamInfo->in.seekg(0, std::ios_base::beg);
    if (!streamInfo->in)
    {
        GetLogger()->error("Could not determine file size: {}\n", path);
        return {};
    }

    streamInfo->stream.descriptor.pointer = &streamInfo->in;
    streamInfo->stream.read = &readFunc;
    streamInfo->stream.close = &closeFunc;

    FT_Open_Args args;
    std::memset(&args, 0, sizeof(args));
    args.flags = FT_OPEN_STREAM;
    args.stream = &streamInfo->stream;

    UniqueFTFace face;
    if (FT_Face f; FT_Open_Face(ft, &args, static_cast<FT_Long>(index), &f) == 0)
    {
        face = UniqueFTFace(f);
    }
    else
    {
        GetLogger()->error("Could not open font {}\n", path);
        return {};
    }

    if (!FT_IS_SCALABLE(face.get()))
    {
        GetLogger()->error("Font is not scalable: {}\n", path);
        return {};
    }

    if (FT_Select_Charmap(face.get(), FT_ENCODING_UNICODE) != 0)
    {
        GetLogger()->error("Font has no Unicode character map: {}\n", path);
        return {};
    }

    if (FT_Set_Char_Size(face.get(), 0, size, dpi, dpi) != 0)
    {
        GetLogger()->error("Could not set font size {}: {}\n", size, path);
        return {};
    }

    return {std::move(face), std::move(streamInfo)};
}

} // end unnamed namespace

struct TextureFontPrivate
{
    static constexpr std::size_t MaxInstances = 128;

    static constexpr GLuint VertexLocation = 0;
    static constexpr GLuint PositionLocation = 1;
    static constexpr GLuint SizeLocation = 2;
    static constexpr GLuint TexCoordLocation = 3;
    static constexpr GLuint TexSizeLocation = 4;

    struct FontInstance
    {
        Eigen::Vector2f position;
        Eigen::Vector2f size;
        Eigen::Vector2f texCoord;
        Eigen::Vector2f texSize;
        Eigen::Vector4f color;
    };

    static_assert(std::is_standard_layout_v<FontInstance>);

    explicit TextureFontPrivate(const std::shared_ptr<FontCache>& fontCache);

    std::pair<float, float> render(std::u16string_view line, float x, float y);

    bool                       loadFont(const std::filesystem::path &filename,
                                        unsigned int index,
                                        float size, bool bold);
    std::pair<float, float>    renderPlatform(std::u16string_view line, float x, float y);
    void                       resetPlatformAtlas();
    void                       updateProperties(float, FT_UInt);
    void                       buildAtlas();
    void                       computeTextureSize();
    bool                       loadGlyphInfo(FT_ULong /*ch*/, Glyph & /*c*/) const;
    void                       initCommonGlyphs();
    int                        getCommonGlyphsCount();
    const Glyph &              getGlyph(std::int32_t /*ch*/, char16_t /*fallback*/);
    const Glyph &              getGlyph(FT_ULong /* ch */);
    [[nodiscard]] std::size_t  toPos(FT_ULong /*ch*/) const;
    void                       optimize();
    CelestiaGLProgram         *getProgram();
    void                       flush();

    const Renderer    *m_renderer;
    std::shared_ptr<FontCache> m_fontCache;
    CelestiaGLProgram *m_prog{ nullptr };

    // The stream info must be destroyed AFTER the font face, so it must come
    // first in the parameter list
    std::unique_ptr<StreamInfo> m_streamInfo;
    UniqueFTFace m_face; // font face
    std::unique_ptr<PlatformFontData> m_platform;

    FontDescriptor m_descriptor;
    FontMetrics m_metrics;

    int m_texWidth{ 0 };
    int m_texHeight{ 0 };

    std::unique_ptr<ImageTexture> m_tex; // texture object

    std::vector<Glyph> m_glyphs; // character information

    static constexpr std::array<UnicodeBlock, 2> s_unicodeBlocks
    {
        UnicodeBlock{ 0x0020, 0x007e }, // Basic Latin
        UnicodeBlock{ 0x03b1, 0x03cf }, // Lowercase Greek
    };

    int m_commonGlyphsCount{ 0 };
    int m_inserted{ 0 };

    Eigen::Matrix4f m_projection;
    Eigen::Matrix4f m_modelView;

    // We only ever create TextureFontPrivate on the heap, so using an array here should be fine
    std::array<FontInstance, MaxInstances> m_instances;
    unsigned int m_instanceCount{ 0 };

    gpu::VertexObject      m_vao;
    gpu::VertexObject      m_colorVao;
    gpu::Buffer::SharedPtr m_vbo;

    Eigen::Vector4f m_color{ Eigen::Vector4f::Zero() };
    bool m_useInstanceColor{ false };
    bool m_shaderInUse{ false };
};


TextureFontPrivate::TextureFontPrivate(const std::shared_ptr<FontCache>& fontCache) :
    m_renderer(fontCache->m_renderer),
    m_fontCache(fontCache),
    m_vao(m_renderer->device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip)),
    m_colorVao(m_renderer->device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip))
{
    constexpr std::array<std::uint8_t, 8> vertexData{ 0, 0, 255, 0, 0, 255, 255, 255 };
    m_vao.addVertexBuffer(
        m_renderer->device().createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{vertexData})),
        VertexLocation,
        2,
        gpu::VertexObject::DataType::UnsignedByte,
        true);
    m_vao.setCount(4);

    m_vbo = m_renderer->device().createBuffer(gpu::Buffer::Type::Vertex,
                                              sizeof(FontInstance) * MaxInstances,
                                              gpu::Buffer::Usage::Stream);

    m_vao.addInstanceBuffer(
        m_vbo,
        PositionLocation,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, position));

    m_vao.addInstanceBuffer(
        m_vbo,
        SizeLocation,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, size));

    m_vao.addInstanceBuffer(
        m_vbo,
        TexCoordLocation,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, texCoord));

    m_vao.addInstanceBuffer(
        m_vbo,
        TexSizeLocation,
        2,
        gpu::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, texSize));

    // Other text users supply a constant color, including floating-point HUD colors.
    m_colorVao.setCount(m_vao.count());
    for (const auto& attribute : m_vao.layout().attributes)
        m_colorVao.addAttribute(attribute);
    m_colorVao.addInstanceBuffer(m_vbo, CelestiaGLProgram::ColorAttributeIndex, 4,
                                 gpu::VertexObject::DataType::Float, false,
                                 sizeof(FontInstance), offsetof(FontInstance, color));
}

bool
TextureFontPrivate::loadGlyphInfo(FT_ULong ch, Glyph &c) const
{
    const auto* g = m_face->glyph;
    if (FT_Load_Char(m_face.get(), ch, FT_LOAD_RENDER) != 0)
    {
        c.ch = 0;
        return false;
    }

    c.ch = ch;
    c.ax = static_cast<int>(g->advance.x >> 6);
    c.ay = static_cast<int>(g->advance.y >> 6);
    c.bw = g->bitmap.width;
    c.bh = g->bitmap.rows;
    c.bl = g->bitmap_left;
    c.bt = g->bitmap_top;
    return true;
}

void
TextureFontPrivate::initCommonGlyphs()
{
    if (!m_glyphs.empty())
        return;

    m_glyphs.reserve(256);

    for (auto const &block : s_unicodeBlocks)
    {
        for (FT_ULong ch = block.first, e = block.last; ch <= e; ch++)
        {
            Glyph c;
            if (!loadGlyphInfo(ch, c))
                GetLogger()->warn("Loading character {:x} failed!\n", static_cast<unsigned>(ch));
            m_glyphs.push_back(c); // still pushing empty
        }
    }
}

void
TextureFontPrivate::computeTextureSize()
{
    int roww = 0;
    int rowh = 0;
    int w    = 0;
    int h    = 0;

    // Find minimum size for a texture holding all visible ASCII characters
    for (const auto &c : m_glyphs)
    {
        if (c.ch == 0) continue; // skip bad glyphs

        if (roww + static_cast<int>(c.bw) + 1 >= celestia::gl::maxTextureSize)
        {
            w = std::max(w, roww);
            h += rowh;
            roww = 0;
            rowh = 0;
        }
        roww += c.bw + 1;
        rowh = std::max(rowh, static_cast<int>(c.bh));
    }

    w = std::max(w, roww);
    h += rowh;

    m_texWidth  = w;
    m_texHeight = h;
}

bool
TextureFontPrivate::loadFont(const std::filesystem::path &filename, unsigned int index, float size, bool bold)
{
    assert(m_face == nullptr);

    float scale = m_renderer->getTextScaleFactor();
    auto screenDpi = static_cast<FT_UInt>(m_renderer->getScreenDpi());
    if (auto provider = m_renderer->getFontProvider())
    {
        float pixels = size * scale * static_cast<float>(screenDpi) / 72.0f;
        if (!std::isfinite(pixels) || pixels <= 0.0f || pixels > 1024.0f)
        {
            GetLogger()->error("Invalid platform font size: {}\n", pixels);
            return false;
        }
        auto session = provider->create({filename, static_cast<int>(index), pixels, bold, uloc_getDefault()});
        if (!session)
        {
            GetLogger()->error("Could not create platform font: {}\n", filename);
            return false;
        }
        auto metrics = session->metrics();
        if (!std::isfinite(metrics.ascent) || !std::isfinite(metrics.descent) ||
            metrics.ascent < 0.0f || metrics.descent < 0.0f ||
            metrics.ascent + metrics.descent > 16384.0f)
        {
            GetLogger()->error("Invalid platform font metrics\n");
            return false;
        }
        m_platform = std::make_unique<PlatformFontData>(std::move(provider), std::move(session));
        m_descriptor = {size, scale, screenDpi, filename, index, bold};
        m_metrics = {static_cast<int>(std::ceil(metrics.ascent)), static_cast<int>(std::ceil(metrics.descent))};
        m_texWidth = m_texHeight = std::min(2048, celestia::gl::maxTextureSize);
        if (m_texWidth < 4)
        {
            GetLogger()->error("Platform font atlas requires a current GL context\n");
            return false;
        }
        resetPlatformAtlas();
        return true;
    }

    const auto charSize = scaledCharSize(size, scale);
    if (charSize == 0)
    {
        GetLogger()->error("Invalid font size {} at scale {}\n", size, scale);
        return false;
    }
    auto [face, streamInfo] = LoadFontFace(m_fontCache->m_ftLibrary.get(), filename, index, charSize, screenDpi);
    if (!face)
        return false;

    m_streamInfo = std::move(streamInfo);
    m_face = std::move(face);
    m_descriptor.size = size;
    updateProperties(scale, screenDpi);
    return true;
}

void
TextureFontPrivate::updateProperties(float scale, FT_UInt screenDpi)
{
    m_descriptor.scale = scale;
    m_descriptor.screenDpi = screenDpi;
    buildAtlas();

    m_metrics.maxAscent = static_cast<int>(m_face->size->metrics.ascender >> 6);
    m_metrics.maxDescent = static_cast<int>(-m_face->size->metrics.descender >> 6);
}

void
TextureFontPrivate::buildAtlas()
{
    initCommonGlyphs();
    computeTextureSize();

    // Create an image that will be used to hold all glyphs
    auto img = std::make_unique<Image>(PixelFormat::R8, m_texWidth, m_texHeight);

    // Paste all glyph bitmaps into the texture, remembering the offset
    int ox = 0;
    int oy = 0;
    int rowh = 0;

    const auto* g = m_face->glyph;
    for (auto &c : m_glyphs)
    {
        if (c.ch == 0)
            continue; // skip bad glyphs

        if (FT_Load_Char(m_face.get(), c.ch, FT_LOAD_RENDER) != 0)
        {
            GetLogger()->warn("Loading character {:x} failed!\n", static_cast<unsigned>(c.ch));
            c.ch = 0;
            continue;
        }

        // compute subimage position
        if (ox + int(g->bitmap.width) > int(m_texWidth))
        {
            oy += rowh;
            rowh = 0;
            ox   = 0;
        }

        // copy glyph image to the destination image
        auto bitmapRows = static_cast<int>(g->bitmap.rows);
        for (int y = 0; y < bitmapRows; y++)
        {
            std::byte *dst = img->getPixelRow(oy + y) + ox * img->getComponents();
            const unsigned char *src = g->bitmap.buffer + y * g->bitmap.width;
            std::memcpy(dst, src, g->bitmap.width);
        }

        c.tx = static_cast<float>(ox) / static_cast<float>(m_texWidth);
        c.ty = static_cast<float>(oy) / static_cast<float>(m_texHeight);

        rowh = std::max(rowh, static_cast<int>(g->bitmap.rows));
        ox += g->bitmap.width + 1;
    }

    m_tex = std::make_unique<ImageTexture>(m_renderer->device(), *img, Texture::EdgeClamp, Texture::NoMipMaps);
}

int
TextureFontPrivate::getCommonGlyphsCount()
{
    if (m_commonGlyphsCount == 0)
    {
        for (auto const &block : s_unicodeBlocks)
            m_commonGlyphsCount += (block.last - block.first + 1);
    }
    return m_commonGlyphsCount;
}

std::size_t
TextureFontPrivate::toPos(FT_ULong ch) const
{
    std::size_t pos = 0;

    if (ch > s_unicodeBlocks.back().last)
        return INVALID_POS;

    for (const auto &r : s_unicodeBlocks)
    {
        if (ch < r.first)
            return INVALID_POS;

        if (ch <= r.last)
            return pos + ch - r.first;

        pos += r.last - r.first + 1;
    }
    return INVALID_POS;
}

const Glyph &
TextureFontPrivate::getGlyph(std::int32_t ch, char16_t fallback)
{
    if (ch >= 0 && ch < 0x110000)
    {
        auto ulch = static_cast<FT_ULong>(ch);
        const Glyph& g = getGlyph(ulch);
        if (g.ch == ulch)
            return g;
    }

    return getGlyph(static_cast<FT_ULong>(fallback));
}

const Glyph &
TextureFontPrivate::getGlyph(FT_ULong ch)
{
    if (auto pos = toPos(ch); pos != INVALID_POS)
        return m_glyphs[pos];

    if (auto it = std::ranges::find(m_glyphs.cbegin() + getCommonGlyphsCount(),
                                    m_glyphs.cend(),
                                    ch, &Glyph::ch);
        it != m_glyphs.cend())
    {
        return *it;
    }

    Glyph c;
    if (!loadGlyphInfo(ch, c))
        return g_badGlyph;

    flush(); // render text to avoid garbled output due to changed texture

    m_glyphs.push_back(c);
    if (++m_inserted == 10) optimize();
    buildAtlas();

    return m_glyphs.back();
}

void
TextureFontPrivate::optimize()
{
    m_inserted = 0;
}

/*
 * Render text using the currently loaded font and currently set font size.
 * Rendering starts at coordinates (x, y), z is always 0.
 * The pixel coordinates that the FreeType2 library uses are scaled by (sx, sy).
 */
std::pair<float, float>
TextureFontPrivate::render(std::u16string_view line, float x, float y)
{
    if (m_platform)
        return renderPlatform(line, x, y);

    if (m_tex == nullptr)
        return {0.0f, 0.0f};

    std::u16string_view::size_type i = 0;
    while (i < line.size())
    {
        std::int32_t ch;
        if (line[i] < 0xd800 || line[i] >= 0xe000)
        {
            // BMP character: one UTF-16 unit
            ch = static_cast<std::int32_t>(line[i]);
            ++i;
        }
        else if (line[i] < 0xdc00 && (i + 1) < line.size() &&
            line[i + 1] >= 0xdc00 && line[i + 1] < 0xe000)
        {
            // Decode surrogate pair
            ch = (((static_cast<std::int32_t>(line[i]) - 0xd7c0) << 10) |
                  (static_cast<std::int32_t>(line[i + 1])));
            i += 2;
        }
        else
        {
            // Invalid surrogate pair
            ++i;
            continue;
        }
        auto &g = getGlyph(ch, u'?');
        if (g.bw > 0 && g.bh > 0)
        {
            // Only render characters if they have bitmaps
            assert(m_instanceCount < MaxInstances);
            auto& instance = m_instances[m_instanceCount];
            instance.color = m_color;

            // Make Sonar stop complaining about precision issues
            instance.position = Eigen::Vector2f(x + g.bl, y + g.bt - g.bh); //NOSONAR
            instance.size = Eigen::Vector2f(g.bw, g.bh);
            instance.texCoord = Eigen::Vector2f(g.tx, g.ty);
            instance.texSize = Eigen::Vector2f(instance.size.x() / m_texWidth, instance.size.y() / m_texHeight); //NOSONAR

            ++m_instanceCount;
            if (m_instanceCount == MaxInstances)
                flush();
        }

        // Advance the cursor to the start of the next character
        x += static_cast<float>(g.ax);
        y += static_cast<float>(g.ay);
    }

    return {x, y};
}

void
TextureFontPrivate::resetPlatformAtlas()
{
    flush();
    auto& platform = *m_platform;
    platform.glyphLookup.fill({});
    platform.glyphs.clear();
    platform.cachedGlyphs.clear();
    platform.atlasX = platform.atlasY = 1;
    platform.atlasRowHeight = 0;
    Image image(PixelFormat::R8, m_texWidth, m_texHeight);
    for (int row = 0; row < m_texHeight; ++row)
        std::memset(image.getPixelRow(row), 0, m_texWidth);
    m_tex = std::make_unique<ImageTexture>(m_renderer->device(), image, Texture::EdgeClamp, Texture::NoMipMaps);
}

std::pair<float, float>
TextureFontPrivate::renderPlatform(std::u16string_view line, float x, float y)
{
    auto& platform = *m_platform;
    auto layout = platform.font.layout(line);
    if (!layout)
    {
        GetLogger()->error("Platform text shaping failed\n");
        return {x, y};
    }

    std::vector<celestia::font::Bitmap> bitmaps;
    platform.cachedGlyphs.clear();
    platform.cachedGlyphs.reserve(layout->glyphs.size());
    bool missing = false;
    for (const auto& glyph : layout->glyphs)
    {
        PlatformGlyphView key{glyph.face.get(), glyph.index};
        auto& slot = platform.glyphLookup[key.index % platform.glyphLookup.size()];
        if (slot.glyph == nullptr || slot.key.face != key.face || slot.key.index != key.index)
        {
            auto found = platform.glyphs.find(key);
            if (found == platform.glyphs.end())
            {
                missing = true;
                break;
            }
            // Map rehashing preserves pointers; atlas reset invalidates all slots.
            slot = {key, &found->second};
        }
        platform.cachedGlyphs.push_back(slot.glyph);
    }
    // Include cached glyphs in a cold batch: an atlas rollover during this
    // line can evict them. Warm draws never cross JNI or rasterize.
    if (missing)
    {
        if (!platform.font.session().rasterize(layout->glyphs, bitmaps) ||
            bitmaps.size() != layout->glyphs.size())
        {
            GetLogger()->error("Platform glyph rasterization failed\n");
            return {x, y};
        }
        for (const auto& bitmap : bitmaps)
        {
            if (bitmap.width < 0 || bitmap.height < 0 ||
                bitmap.width > m_texWidth - 2 || bitmap.height > m_texHeight - 2 ||
                bitmap.alpha.size() != static_cast<std::size_t>(bitmap.width) * bitmap.height)
            {
                GetLogger()->error("Invalid or oversized platform glyph bitmap\n");
                return {x, y};
            }
        }
        m_tex->bind(0);
    }

    for (std::size_t i = 0; i < layout->glyphs.size(); ++i)
    {
        const auto& positioned = layout->glyphs[i];
        const Glyph* cached;
        if (!missing)
            cached = platform.cachedGlyphs[i];
        else
        {
            auto it = platform.glyphs.find(PlatformGlyphView{positioned.face.get(), positioned.index});
            if (it == platform.glyphs.end())
            {
                const auto& bitmap = bitmaps[i];
                if (platform.atlasX + bitmap.width + 1 > m_texWidth)
                {
                    platform.atlasX = 1;
                    platform.atlasY += platform.atlasRowHeight;
                    platform.atlasRowHeight = 0;
                }
                if (platform.atlasY + bitmap.height + 1 > m_texHeight || platform.glyphs.size() >= 16384)
                {
                    resetPlatformAtlas();
                    m_tex->bind(0);
                }

                Glyph glyph{};
                glyph.bw = bitmap.width;
                glyph.bh = bitmap.height;
                glyph.bl = bitmap.left;
                glyph.bt = bitmap.top;
                glyph.tx = static_cast<float>(platform.atlasX) / m_texWidth;
                glyph.ty = static_cast<float>(platform.atlasY) / m_texHeight;
                if (bitmap.width != 0 && bitmap.height != 0)
                {
                    GLint alignment;
                    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, platform.atlasX, platform.atlasY, bitmap.width, bitmap.height,
                                    GL_RED, GL_UNSIGNED_BYTE, bitmap.alpha.data());
                    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
                    platform.atlasX += bitmap.width + 2;
                    platform.atlasRowHeight = std::max(platform.atlasRowHeight, bitmap.height + 2);
                }
                it = platform.glyphs.emplace(PlatformGlyphKey{positioned.face, positioned.index}, glyph).first;
            }
            cached = &it->second;
        }
        const auto& glyph = *cached;
        if (glyph.bw == 0 || glyph.bh == 0)
            continue;
        auto& instance = m_instances[m_instanceCount++];
        instance.color = m_color;
        instance.position = Eigen::Vector2f(x + positioned.x + glyph.bl, y + positioned.y + glyph.bt - glyph.bh);
        instance.size = Eigen::Vector2f(glyph.bw, glyph.bh);
        instance.texCoord = Eigen::Vector2f(glyph.tx, glyph.ty);
        instance.texSize = Eigen::Vector2f(instance.size.x() / m_texWidth, instance.size.y() / m_texHeight);
        if (m_instanceCount == MaxInstances)
            flush();
    }
    return {x + layout->advance, y};
}

CelestiaGLProgram *
TextureFontPrivate::getProgram()
{
    if (auto* prog = m_renderer->annotationTextShader())
        return prog;
    if (m_prog == nullptr)
        m_prog = m_renderer->getShaderManager().getShader(StaticShader::Text);
    return m_prog;
}

void
TextureFontPrivate::flush()
{
    if (m_instanceCount == 0)
        return;

    m_tex->bind(0);
    m_vbo->setData(std::as_bytes(std::span{m_instances.data(), m_instanceCount}), gpu::Buffer::Usage::Stream);
    (m_useInstanceColor ? m_colorVao : m_vao).drawInstances(m_instanceCount);

    m_instanceCount = 0;
}

TextureFont::TextureFont(CreateToken, const std::shared_ptr<FontCache>& fontCache) :
    m_impl(std::make_unique<TextureFontPrivate>(fontCache))
{
}

// Needs to have the definition of TextureFontPrivate visible when we define this
TextureFont::~TextureFont() = default;

/**
 * Render a string with the specified offset
 *
 * Render a string with the specified offset. Do *not* automatically update
 * the modelview transform.
 *
 * @param line -- line to render
 * @param xoffset -- horizontal offset
 * @param yoffset -- vertical offset
 * @return the start position for the next glyph
 */
std::pair<float, float>
TextureFont::render(std::u16string_view line, float xoffset, float yoffset) const
{
    return m_impl->render(line, xoffset, yoffset);
}

/**
 * Calculate string width in pixels
 *
 * Calculate string width using the current font.
 *
 * @param line -- string to calculate width
 * @return string width in pixels
 */
int
TextureFont::getWidth(std::u16string_view line) const
{
    if (m_impl->m_platform)
    {
        if (auto layout = m_impl->m_platform->font.layout(line))
            return static_cast<int>(std::ceil(layout->advance));
        GetLogger()->error("Platform text measurement failed\n");
        return 0;
    }
    int  width     = 0;
    for (auto ch : line)
    {
        auto &g = m_impl->getGlyph(ch, u'?');
        width += g.ax;
    }

    return width;
}

/**
 * Return line height for the current font as sum of the maximal ascent and the
 * maximal descent.
 */
int
TextureFont::getHeight() const
{
    return m_impl->m_metrics.maxAscent + m_impl->m_metrics.maxDescent;
}

/**
 * Return the maximal ascent for the current font.
 */
int
TextureFont::getMaxAscent() const
{
    return m_impl->m_metrics.maxAscent;
}

/**
 * Return the maximal descent for the current font.
 */
int
TextureFont::getMaxDescent() const
{
    return m_impl->m_metrics.maxDescent;
}

/**
 * Use the current font for text rendering.
 */
void
TextureFont::bind()
{
    auto *prog = m_impl->getProgram();
    if (prog == nullptr || m_impl->m_tex == nullptr)
        return;

    prog->use();
    prog->setMVPMatrices(m_impl->m_projection, m_impl->m_modelView);
    m_impl->m_shaderInUse = true;
}

void
TextureFont::setColor(const Color& color)
{
    if (!m_impl->m_useInstanceColor)
        flush();
    m_impl->m_color = color.toVector4();
    m_impl->m_useInstanceColor = true;
}

/**
 * Assign Projection and ModelView matrices for the current font.
 */
void
TextureFont::setMVPMatrices(const Eigen::Matrix4f &p, const Eigen::Matrix4f &m)
{
    m_impl->m_projection = p;
    m_impl->m_modelView  = m;
    auto *prog         = m_impl->getProgram();
    if (prog != nullptr && m_impl->m_shaderInUse)
    {
        flush();
        prog->setMVPMatrices(p, m);
    }
}

/**
 * Stop the current font usage.
 */
void
TextureFont::unbind()
{
    flush();
    if (m_impl->m_useInstanceColor)
    {
        const auto& c = m_impl->m_color;
        gpu::VertexObject::setConstant(CelestiaGLProgram::ColorAttributeIndex, c.x(), c.y(), c.z(), c.w());
        m_impl->m_useInstanceColor = false;
    }
    m_impl->m_shaderInUse = false;
}

/**
 * Perform all delayed text rendering operations.
 */
void
TextureFont::flush()
{
    m_impl->flush();
}

bool
TextureFont::expectsLogicalText() const
{
    return m_impl->m_platform != nullptr;
}

bool
TextureFont::update()
{
    auto newDpi = static_cast<FT_UInt>(m_impl->m_renderer->getScreenDpi());
    auto newScale = m_impl->m_renderer->getTextScaleFactor();
    if (newDpi == m_impl->m_descriptor.screenDpi && newScale == m_impl->m_descriptor.scale)
        return true;

    m_impl->flush();
    if (m_impl->m_platform)
    {
        const auto& desc = m_impl->m_descriptor;
        auto replacement = std::make_unique<TextureFontPrivate>(m_impl->m_fontCache);
        if (!replacement->loadFont(desc.path, desc.index, desc.size, desc.bold))
            return false;
        m_impl = std::move(replacement);
        return true;
    }

    const auto charSize = scaledCharSize(m_impl->m_descriptor.size, newScale);
    if (charSize == 0 || FT_Set_Char_Size(m_impl->m_face.get(), 0, charSize, newDpi, newDpi) != 0)
    {
        GetLogger()->warn("Could not update font for dpi or font scale change\n");
        return false;
    }

    m_impl->m_glyphs.clear();
    m_impl->updateProperties(newScale, newDpi);
    return true;
}

std::shared_ptr<TextureFont>
TextureFont::load(const std::shared_ptr<FontCache>& fontCache,
                  const std::filesystem::path& path,
                  unsigned int index,
                  float size,
                  bool bold)
{
    auto font = std::make_shared<TextureFont>(CreateToken{}, fontCache);
    if (!font->m_impl->loadFont(path, index, size, bold))
    {
        GetLogger()->error("Could not load font at path: {} index: {} size: {}\n", path, index, size);
        return nullptr;
    }

    return font;
}

} // end namespace celestia::ttf
