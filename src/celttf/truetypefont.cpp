// truetypefont.cpp
//
// Copyright (C) 2019-2022, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "truetypefont.h"
#include "fontatlas.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <memory>
#include <span>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <boost/container_hash/hash.hpp>

#include <celcompat/charconv.h>
#include <celengine/glsupport.h>
#include <celengine/render.h>
#include <celengine/texture.h>
#include <celimage/image.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celutil/utf8.h>

#define DUMP_TEXTURE 0

#if DUMP_TEXTURE
#include <fstream>
#endif

using celestia::compat::from_chars;
using celestia::engine::Image;
using celestia::engine::PixelFormat;
using celestia::util::GetLogger;
namespace gl = celestia::gl;
namespace util = celestia::util;

namespace
{

struct FontDescriptor
{
    std::filesystem::path path;
    int index;
    int size;
    float scale;
    int screenDpi;
};

struct FontMetrics
{
    int maxAscent;
    int maxDescent;
};

} // end unnamed namespace

struct TextureFontPrivate
{
    static constexpr std::size_t MaxInstances = 128; // This gives BO size 4kB

    static constexpr GLuint VertexLocation = 0;
    static constexpr GLuint PositionLocation = 1;
    static constexpr GLuint SizeLocation = 2;
    static constexpr GLuint TexCoordLocation = 3;
    static constexpr GLuint TexSizeLocation = 4;

    using FontInstance = celestia::ttf::GlyphInstance;

    static_assert(std::is_standard_layout_v<FontInstance>);

    TextureFontPrivate(const Renderer *renderer);
    ~TextureFontPrivate();
    TextureFontPrivate() = delete;
    TextureFontPrivate(const TextureFontPrivate &) = delete;
    TextureFontPrivate(TextureFontPrivate &&) = default;
    TextureFontPrivate &operator=(const TextureFontPrivate &) = delete;
    TextureFontPrivate &operator=(TextureFontPrivate &&) = default;

    std::pair<float, float> render(std::u16string_view line, float x, float y);

    bool                       loadFont(const std::filesystem::path &filename, int index, int size);
    bool                       prepareGlyphs(std::u16string_view);
    CelestiaGLProgram         *getProgram();
    void                       flush();

    const Renderer    *m_renderer;
    CelestiaGLProgram *m_prog{ nullptr };

    FontDescriptor m_descriptor;
    FontMetrics m_metrics;

    std::unique_ptr<ImageTexture> m_tex;
    std::unique_ptr<celestia::ttf::FontAtlas> m_atlas;
    std::uint64_t m_revision{ 0 };

    Eigen::Matrix4f m_projection;
    Eigen::Matrix4f m_modelView;

    // We only ever create TextureFontPrivate on the heap, so using an array here should be fine
    std::array<FontInstance, MaxInstances> m_instances;
    unsigned int m_instanceCount{ 0 };

    gl::VertexObject      m_vao{ gl::VertexObject::Primitive::TriangleStrip };
    gl::Buffer::SharedPtr m_vbo;

    bool m_shaderInUse{ false };
};


TextureFontPrivate::TextureFontPrivate(const Renderer *renderer) : m_renderer(renderer)
{
    constexpr std::array<std::uint8_t, 8> vertexData{ 0, 0, 255, 0, 0, 255, 255, 255 };
    m_vao.addVertexBuffer(
        gl::Buffer::create(gl::Buffer::TargetHint::Array, std::as_bytes(std::span{vertexData})),
        VertexLocation,
        2,
        gl::VertexObject::DataType::UnsignedByte,
        true);
    m_vao.setCount(4);

    m_vbo = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                               static_cast<GLsizeiptr>(sizeof(FontInstance) * MaxInstances),
                               gl::Buffer::BufferUsage::StreamDraw);

    m_vao.addInstanceBuffer(
        m_vbo,
        PositionLocation,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, position));

    m_vao.addInstanceBuffer(
        m_vbo,
        SizeLocation,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, size));

    m_vao.addInstanceBuffer(
        m_vbo,
        TexCoordLocation,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, texCoord));

    m_vao.addInstanceBuffer(
        m_vbo,
        TexSizeLocation,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(FontInstance),
        offsetof(FontInstance, texSize));
}

TextureFontPrivate::~TextureFontPrivate() = default;

bool
TextureFontPrivate::loadFont(const std::filesystem::path& filename, int index, int size)
{
    std::string error;
    float scale = m_renderer->getTextScaleFactor();
    int dpi = m_renderer->getScreenDpi();
    m_atlas = celestia::ttf::FontAtlas::create(filename, index, size, dpi, scale, gl::maxTextureSize, error);
    if (m_atlas == nullptr)
    {
        GetLogger()->error("{}\n", error);
        return false;
    }
    m_descriptor = { filename, index, size, scale, dpi };
    m_metrics = { m_atlas->ascent(), m_atlas->descent() };
    return prepareGlyphs({});
}

bool
TextureFontPrivate::prepareGlyphs(std::u16string_view text)
{
    std::string error;
    if (!m_atlas->prepare(text, error))
    {
        GetLogger()->error("{}\n", error);
        return false;
    }
    if (m_revision != m_atlas->revision())
    {
        flush();
        m_tex = std::make_unique<ImageTexture>(m_atlas->image(), Texture::EdgeClamp, Texture::NoMipMaps);
        m_tex->bind();
        m_revision = m_atlas->revision();
    }
    return true;
}

std::pair<float, float>
TextureFontPrivate::render(std::u16string_view line, float x, float y)
{
    if (!prepareGlyphs(line))
        return { x, y };
    std::vector<FontInstance> instances;
    std::pair<float, float> end;
    std::string error;
    if (!m_atlas->layout(line, x, y, instances, end, error))
    {
        GetLogger()->error("{}\n", error);
        return { x, y };
    }
    m_tex->bind();
    for (const auto& instance : instances)
    {
        m_instances[m_instanceCount++] = instance;
        if (m_instanceCount == MaxInstances)
            flush();
    }
    return end;
}

CelestiaGLProgram *
TextureFontPrivate::getProgram()
{
    if (m_prog == nullptr)
        m_prog = m_renderer->getShaderManager().getShader(StaticShader::Text);
    return m_prog;
}

void
TextureFontPrivate::flush()
{
    if (m_instanceCount == 0)
        return;

    m_vbo->invalidateData().setSubData(0, std::as_bytes(std::span{m_instances.data(), m_instanceCount}));
    m_vao.drawInstances(m_instanceCount);
    m_vbo->unbind();

    m_instanceCount = 0;
}

TextureFont::TextureFont(const Renderer *renderer) :
    impl(std::make_unique<TextureFontPrivate>(renderer))
{
}

TextureFont::TextureFont(BackendTag) {}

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
    return impl->render(line, xoffset, yoffset);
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
    return impl->prepareGlyphs(line) ? impl->m_atlas->width(line) : 0;
}

/**
 * Return line height for the current font as sum of the maximal ascent and the
 * maximal descent.
 */
int
TextureFont::getHeight() const
{
    return impl->m_metrics.maxAscent + impl->m_metrics.maxDescent;
}

/**
 * Return the maximal ascent for the current font.
 */
int
TextureFont::getMaxAscent() const
{
    return impl->m_metrics.maxAscent;
}

/**
 * Set the maximal ascent for the current font.
 */
void
TextureFont::setMaxAscent(int _maxAscent)
{
    impl->m_metrics.maxAscent = _maxAscent;
}

/**
 * Return the maximal descent for the current font.
 */
int
TextureFont::getMaxDescent() const
{
    return impl->m_metrics.maxDescent;
}

/**
 * Set the maximal descent for the current font.
 */
void
TextureFont::setMaxDescent(int _maxDescent)
{
    impl->m_metrics.maxDescent = _maxDescent;
}

/**
 * Use the current font for text rendering.
 */
void
TextureFont::bind()
{
    auto *prog = impl->getProgram();
    if (prog == nullptr || impl->m_tex == nullptr)
        return;

    glActiveTexture(GL_TEXTURE0);
    impl->m_tex->bind();
    prog->use();
    prog->samplerParam("atlasTex") = 0;
    prog->setMVPMatrices(impl->m_projection, impl->m_modelView);
    impl->m_shaderInUse = true;
}

/**
 * Assign Projection and ModelView matrices for the current font.
 */
void
TextureFont::setMVPMatrices(const Eigen::Matrix4f &p, const Eigen::Matrix4f &m)
{
    impl->m_projection = p;
    impl->m_modelView  = m;
    auto *prog         = impl->getProgram();
    if (prog != nullptr && impl->m_shaderInUse)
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
    impl->m_shaderInUse = false;
}

/**
 * Perform all delayed text rendering operations.
 */
void
TextureFont::flush()
{
    impl->flush();
}

bool
TextureFont::update()
{
    if (auto [currentDpi, currentScale] = std::make_tuple(impl->m_descriptor.screenDpi, impl->m_descriptor.scale);
        currentDpi != impl->m_renderer->getScreenDpi() || currentScale != impl->m_renderer->getTextScaleFactor())
    {
        if (auto newImpl = std::make_unique<TextureFontPrivate>(impl->m_renderer); newImpl->loadFont(impl->m_descriptor.path, impl->m_descriptor.index, impl->m_descriptor.size))
        {
            impl = std::move(newImpl);
            return true;
        }
        else
        {
            GetLogger()->warn("Could not update font for dpi or font scale change\n");
        }
    }
    return false;
}

struct FontCacheKey
{
    std::filesystem::path filename;
    int index;
    int size;

    bool operator==(const FontCacheKey &other) const noexcept = default;
};

template<> struct std::hash<FontCacheKey>
{
    std::size_t operator()(const FontCacheKey &k) const
    {
        std::size_t seed = 0;
        boost::hash_combine(seed, std::filesystem::hash_value(k.filename));
        boost::hash_combine(seed, k.index);
        boost::hash_combine(seed, k.size);
        return seed;
    }
};

using FontCache = std::unordered_map<FontCacheKey, std::weak_ptr<TextureFont>>;

std::shared_ptr<TextureFont>
LoadTextureFont(const Renderer *r, const std::filesystem::path &filename, std::optional<int> index, std::optional<int> size)
{
    // Init FontCache
    static FontCache *fontCache = nullptr;
    if (fontCache == nullptr)
        fontCache = new FontCache;

    int  parsedIndex = 0;
    int  parsedSize  = TextureFont::kDefaultSize;
    auto path        = ParseFontName(filename, parsedIndex, parsedSize);

    parsedIndex = index.value_or(parsedIndex);
    parsedSize  = size.value_or(parsedSize);

    // Lookup for an existing cached font
    std::weak_ptr<TextureFont> &font = (*fontCache)[{ path, parsedIndex, parsedSize }];
    std::shared_ptr<TextureFont> ret = font.lock();
    if (ret == nullptr)
    {
        ret = std::make_shared<TextureFont>(r);
        if (!ret->impl->loadFont(path, parsedIndex, parsedSize))
        {
            GetLogger()->error("Could not load font at path: {} index: {} size: {}\n", path, parsedIndex, parsedSize);
            return nullptr;
        }

        font = ret;
    }
    return ret;
}
