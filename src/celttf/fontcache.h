#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <unordered_map>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <celutil/uniquedel.h>
#include "texturefont.h"

class Renderer;

namespace celestia::font { class Provider; }

namespace celestia::ttf
{

class FontCache : public std::enable_shared_from_this<FontCache>
{
private:
    struct CreateToken { explicit CreateToken() = default; };
    using UniqueFTLibrary = util::UniquePtrDel<std::pointer_traits<FT_Library>::element_type, &FT_Done_FreeType>;

public:
    FontCache(CreateToken, const Renderer*, UniqueFTLibrary&&);

    static std::shared_ptr<FontCache> create(const Renderer*);

    std::shared_ptr<TextureFont> loadFont(const std::filesystem::path&);
    std::shared_ptr<TextureFont> loadFont(const std::filesystem::path&, unsigned int index, float size);
    std::shared_ptr<TextureFont> loadSystemFont(const std::filesystem::path& defaultFont, bool bold);

private:
    struct CacheKey
    {
        std::filesystem::path path;
        unsigned int index;
        float baseSize;
        const font::Provider* provider;

        bool operator==(const CacheKey&) const noexcept = default;
    };

    struct CacheKeyHash
    {
        std::size_t operator()(const CacheKey&) const;
    };

    const Renderer* m_renderer;
    UniqueFTLibrary m_ftLibrary;
    std::unordered_map<CacheKey, std::weak_ptr<TextureFont>, CacheKeyHash> m_cache;

    friend class TextureFont;
    friend struct TextureFontPrivate;
};

}
