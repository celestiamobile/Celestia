// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from CelestiaUWP's CelestiaComponent/SystemFonts.cpp.

#include "winfontprovider.h"

#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <celttf/fontprovider.h>
#include <celutil/includeicu.h>
#include <celutil/logger.h>
#include <celutil/unicode.h>

namespace celestia::qt
{
namespace
{
using Microsoft::WRL::ComPtr;
using celestia::util::GetLogger;

bool check(HRESULT result, std::string_view operation)
{
    if (SUCCEEDED(result))
        return true;
    GetLogger()->error("DirectWrite {} failed: 0x{:08X}\n", operation, static_cast<std::uint32_t>(result));
    return false;
}

class AnalysisSource final : public IDWriteTextAnalysisSource
{
public:
    AnalysisSource(std::u16string_view text, const std::wstring& locale) :
        text(reinterpret_cast<const wchar_t*>(text.data()), text.size()), locale(locale) {}

    IFACEMETHODIMP QueryInterface(REFIID iid, void** value) override
    {
        if (value == nullptr)
            return E_POINTER;
        *value = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextAnalysisSource))
            return E_NOINTERFACE;
        *value = static_cast<IDWriteTextAnalysisSource*>(this);
        AddRef();
        return S_OK;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override
    {
        return InterlockedIncrement(&references);
    }

    IFACEMETHODIMP_(ULONG) Release() override
    {
        ULONG count = InterlockedDecrement(&references);
        if (count == 0)
            delete this;
        return count;
    }

    IFACEMETHODIMP GetTextAtPosition(UINT32 position, const WCHAR** value, UINT32* length) override
    {
        *length = position < text.size() ? static_cast<UINT32>(text.size()) - position : 0;
        *value = *length ? text.data() + position : nullptr;
        return S_OK;
    }

    IFACEMETHODIMP GetTextBeforePosition(UINT32 position, const WCHAR** value, UINT32* length) override
    {
        *length = std::min(position, static_cast<UINT32>(text.size()));
        *value = *length ? text.data() : nullptr;
        return S_OK;
    }

    IFACEMETHODIMP_(DWRITE_READING_DIRECTION) GetParagraphReadingDirection() override
    {
        // ICU has already reordered the input into visual, left-to-right order.
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }

    IFACEMETHODIMP GetLocaleName(UINT32 position, UINT32* length, const WCHAR** value) override
    {
        *length = position < text.size() ? static_cast<UINT32>(text.size()) - position : 0;
        *value = locale.c_str();
        return S_OK;
    }

    IFACEMETHODIMP GetNumberSubstitution(UINT32 position, UINT32* length,
        IDWriteNumberSubstitution** value) override
    {
        *length = position < text.size() ? static_cast<UINT32>(text.size()) - position : 0;
        *value = nullptr;
        return S_OK;
    }

private:
    LONG references{1};
    std::wstring text;
    std::wstring locale;
};

struct Face final : font::Face
{
    ComPtr<IDWriteFontFace3> value;
    ComPtr<IDWriteFontFaceReference> reference;
    float pixels{};
    float scale{};
};

struct Glyph
{
    std::shared_ptr<Face> face;
    UINT16 index{};
    float advance{};
};

class Session final : public font::Session
{
public:
    Session(font::Request request, ComPtr<IDWriteFactory2> factory) :
        request(std::move(request)), factory(std::move(factory)), bidi(ubidi_open(), ubidi_close) {}

    bool initialize()
    {
        if (!bidi || !std::isfinite(request.pixelSize) || request.pixelSize <= 0
            || request.pixelSize > 1024 || request.collectionIndex < 0)
        {
            GetLogger()->error("Invalid DirectWrite font request\n");
            return false;
        }
        std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> defaultLocale{};
        if (request.locale.empty())
        {
            if (!GetUserDefaultLocaleName(defaultLocale.data(), static_cast<int>(defaultLocale.size())))
            {
                GetLogger()->error("Could not read Windows font locale: {}\n", GetLastError());
                return false;
            }
            locale = defaultLocale.data();
        }
        else
        {
            std::array<char, LOCALE_NAME_MAX_LENGTH> languageTag{};
            UErrorCode error = U_ZERO_ERROR;
            auto tagLength = uloc_toLanguageTag(request.locale.c_str(), languageTag.data(),
                static_cast<std::int32_t>(languageTag.size()), true, &error);
            if (U_FAILURE(error))
            {
                GetLogger()->error("Invalid DirectWrite font locale: {}\n", u_errorName(error));
                return false;
            }
            // ICU locale IDs (en_US) must become Windows language tags (en-US).
            auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, languageTag.data(),
                tagLength, defaultLocale.data(), static_cast<int>(defaultLocale.size()));
            if (!length)
            {
                GetLogger()->error("Invalid UTF-8 DirectWrite font locale: {}\n", GetLastError());
                return false;
            }
            locale.assign(defaultLocale.data(), length);
        }
        if (!check(factory->GetSystemFontCollection(&collection), "font collection")
            || !check(factory->GetSystemFontFallback(&fallback), "font fallback"))
            return false;

        NONCLIENTMETRICSW ui{};
        ui.cbSize = sizeof(ui);
        if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ui), &ui, 0))
        {
            GetLogger()->error("Could not read Windows UI font: {}\n", GetLastError());
            return false;
        }
        family = ui.lfMessageFont.lfFaceName;
        ComPtr<IDWriteFontFace> value;
        if (request.path.empty())
        {
            UINT32 index{};
            BOOL exists{};
            ComPtr<IDWriteFontFamily> fontFamily;
            ComPtr<IDWriteFont> font;
            if (!check(collection->FindFamilyName(family.c_str(), &index, &exists), "find UI family"))
                return false;
            if (!exists)
            {
                GetLogger()->error("Windows UI font is not in the DirectWrite collection\n");
                return false;
            }
            if (!check(collection->GetFontFamily(index, &fontFamily), "UI family")
                || !check(fontFamily->GetFirstMatchingFont(weight(), DWRITE_FONT_STRETCH_NORMAL,
                    DWRITE_FONT_STYLE_NORMAL, &font), "UI font")
                || !check(font->CreateFontFace(&value), "UI face"))
                return false;
        }
        else
        {
            std::error_code error;
            auto path = std::filesystem::absolute(request.path, error);
            if (error)
            {
                GetLogger()->error("Could not resolve DirectWrite font path {}: {}\n",
                    request.path, error.message());
                return false;
            }
            ComPtr<IDWriteFontFile> file;
            BOOL supported{};
            DWRITE_FONT_FILE_TYPE fileType{};
            DWRITE_FONT_FACE_TYPE faceType{};
            UINT32 count{};
            if (!check(factory->CreateFontFileReference(path.c_str(), nullptr, &file), "font file")
                || !check(file->Analyze(&supported, &fileType, &faceType, &count), "analyze font"))
                return false;
            if (!supported || static_cast<UINT32>(request.collectionIndex) >= count)
            {
                GetLogger()->error("Unsupported DirectWrite font file or collection index: {}\n", request.path);
                return false;
            }
            auto pointer = file.Get();
            if (!check(factory->CreateFontFace(faceType, 1, &pointer, request.collectionIndex,
                DWRITE_FONT_SIMULATIONS_NONE, &value), "file face"))
                return false;
            if (request.bold)
            {
                ComPtr<IDWriteFontFace3> face;
                if (!check(value.As(&face), "file face properties"))
                    return false;
                if (face->GetWeight() < DWRITE_FONT_WEIGHT_SEMI_BOLD
                    && !check(factory->CreateFontFace(faceType, 1, &pointer, request.collectionIndex,
                        DWRITE_FONT_SIMULATIONS_BOLD, value.ReleaseAndGetAddressOf()), "bold file face"))
                    return false;
            }
        }
        primary = intern(value, request.pixelSize);
        return primary != nullptr;
    }

    font::Metrics metrics() const override
    {
        DWRITE_FONT_METRICS1 value{};
        primary->value->GetMetrics(&value);
        return {value.ascent * primary->scale, value.descent * primary->scale};
    }

    bool shape(std::u16string_view text, font::Layout& output) override
    {
        output = {};
        if (text.empty())
            return true;
        if (text.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
        {
            GetLogger()->error("DirectWrite font input exceeds ICU limits\n");
            return false;
        }
        bool plain = request.direction != font::Direction::RightToLeft
            && std::all_of(text.begin(), text.end(), [](char16_t ch) { return ch >= 0x20 && ch <= 0x7e; });
        if (!plain)
        {
            using celestia::util::ApplyBidiAndShaping;
            using celestia::util::ConversionOption;
            if (request.direction == font::Direction::Auto)
            {
                if (!ApplyBidiAndShaping(text, visual,
                    ConversionOption::ArabicShaping | ConversionOption::BidiReordering))
                {
                    GetLogger()->error("DirectWrite font ICU conversion failed\n");
                    return false;
                }
            }
            else
            {
                if (!ApplyBidiAndShaping(text, arabic, ConversionOption::ArabicShaping))
                {
                    GetLogger()->error("DirectWrite font ICU Arabic conversion failed\n");
                    return false;
                }
                UErrorCode error = U_ZERO_ERROR;
                ubidi_setPara(bidi.get(), arabic.data(), static_cast<std::int32_t>(arabic.size()),
                    static_cast<UBiDiLevel>(request.direction == font::Direction::RightToLeft ? UBIDI_RTL : UBIDI_LTR),
                    nullptr, &error);
                if (U_FAILURE(error))
                {
                    GetLogger()->error("DirectWrite font ICU paragraph failed: {}\n", u_errorName(error));
                    return false;
                }
                visual.resize(arabic.size());
                auto length = ubidi_writeReordered(bidi.get(), visual.data(),
                    static_cast<std::int32_t>(visual.size()),
                    UBIDI_DO_MIRRORING | UBIDI_REMOVE_BIDI_CONTROLS, &error);
                if (U_FAILURE(error))
                {
                    GetLogger()->error("DirectWrite font ICU reordering failed: {}\n", u_errorName(error));
                    return false;
                }
                visual.resize(length);
            }
            text = visual;
        }
        output.glyphs.reserve(text.size());
        for (std::size_t offset = 0; offset < text.size();)
        {
            auto start = offset;
            std::uint32_t scalar = text[offset++];
            if (scalar >= 0xd800 && scalar <= 0xdbff && offset < text.size()
                && text[offset] >= 0xdc00 && text[offset] <= 0xdfff)
                scalar = 0x10000 + ((scalar - 0xd800) << 10) + (text[offset++] - 0xdc00);
            if (scalar >= 0xd800 && scalar <= 0xdfff)
            {
                GetLogger()->error("Invalid UTF-16 in DirectWrite font input\n");
                return false;
            }
            auto glyph = getGlyph(scalar, text.substr(start, offset - start));
            if (!glyph)
                return false;
            output.glyphs.push_back({glyph->face, glyph->index, output.advance, 0.0f});
            output.advance += glyph->advance;
        }
        return true;
    }

    bool rasterize(std::span<const font::Glyph> glyphs, std::vector<font::Bitmap>& output) override
    {
        output.clear();
        output.reserve(glyphs.size());
        for (const auto& glyph : glyphs)
        {
            const auto& face = static_cast<const Face&>(*glyph.face);
            auto index = static_cast<UINT16>(glyph.index);
            const float advance = 0;
            DWRITE_GLYPH_RUN run{face.value.Get(), face.pixels, 1, &index, &advance, nullptr, FALSE, 0};
            ComPtr<IDWriteGlyphRunAnalysis> analysis;
            RECT bounds{};
            if (!check(factory->CreateGlyphRunAnalysis(&run, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_ENABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &analysis), "glyph analysis")
                || !check(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &bounds), "glyph bounds"))
                return false;
            font::Bitmap bitmap;
            auto width = static_cast<std::int64_t>(bounds.right) - bounds.left;
            auto height = static_cast<std::int64_t>(bounds.bottom) - bounds.top;
            if (width < 0 || height < 0 || width > 2046 || height > 2046
                || bounds.top == std::numeric_limits<int>::min())
            {
                GetLogger()->error("Invalid DirectWrite glyph bounds\n");
                return false;
            }
            bitmap.width = static_cast<int>(width);
            bitmap.height = static_cast<int>(height);
            bitmap.left = bounds.left;
            bitmap.top = -bounds.top;
            if (bitmap.width && bitmap.height)
            {
                bitmap.alpha.resize(static_cast<std::size_t>(bitmap.width) * bitmap.height);
                // Grayscale analysis uses the 1x1 texture, including fractional coverage.
                if (!check(analysis->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &bounds,
                    bitmap.alpha.data(), static_cast<UINT32>(bitmap.alpha.size())), "glyph mask"))
                    return false;
            }
            output.push_back(std::move(bitmap));
        }
        return true;
    }

private:
    DWRITE_FONT_WEIGHT weight() const
    {
        return request.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    }

    std::shared_ptr<Face> intern(const ComPtr<IDWriteFontFace>& value, float pixels)
    {
        ComPtr<IDWriteFontFace3> face;
        ComPtr<IDWriteFontFaceReference> reference;
        if (!check(value.As(&face), "face properties")
            || !check(face->GetFontFaceReference(&reference), "face reference"))
            return nullptr;
        for (const auto& known : faces)
            if (known->pixels == pixels && reference->Equals(known->reference.Get()))
                return known;
        DWRITE_FONT_METRICS1 metrics{};
        face->GetMetrics(&metrics);
        if (!metrics.designUnitsPerEm || !std::isfinite(pixels) || pixels <= 0 || pixels > 1024)
        {
            GetLogger()->error("Invalid DirectWrite font scale\n");
            return nullptr;
        }
        auto result = std::make_shared<Face>();
        result->value = std::move(face);
        result->reference = std::move(reference);
        result->pixels = pixels;
        result->scale = pixels / metrics.designUnitsPerEm;
        faces.push_back(result);
        return result;
    }

    const Glyph* getGlyph(std::uint32_t scalar, std::u16string_view character)
    {
        Glyph* cached;
        if (scalar < ascii.size())
            cached = &ascii[scalar];
        else
        {
            auto found = glyphCache.find(scalar);
            if (found != glyphCache.end() && found->second.face)
                return &found->second;
            if (glyphCache.size() >= 16384)
                glyphCache.clear();
            cached = &glyphCache[scalar];
        }
        if (cached->face)
            return cached;
        auto face = primary;
        UINT16 index{};
        if (!check(face->value->GetGlyphIndices(&scalar, 1, &index), "glyph index"))
            return nullptr;
        if (!index)
        {
            ComPtr<AnalysisSource> source;
            source.Attach(new AnalysisSource(character, locale));
            UINT32 length{};
            float scale{};
            ComPtr<IDWriteFont> font;
            if (!check(fallback->MapCharacters(source.Get(), 0, static_cast<UINT32>(character.size()),
                collection.Get(), family.c_str(), weight(), DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, &length, &font, &scale), "map fallback"))
                return nullptr;
            if (font)
            {
                ComPtr<IDWriteFontFace> value;
                if (length != character.size())
                {
                    GetLogger()->error("DirectWrite fallback split a Unicode scalar\n");
                    return nullptr;
                }
                if (!check(font->CreateFontFace(&value), "fallback face"))
                    return nullptr;
                face = intern(value, request.pixelSize * scale);
                if (!face || !check(face->value->GetGlyphIndices(&scalar, 1, &index), "fallback index"))
                    return nullptr;
            }
        }
        if (!index)
            GetLogger()->warn("No DirectWrite glyph for U+{:04X}; rendering .notdef\n", scalar);
        DWRITE_GLYPH_METRICS metrics{};
        if (!check(face->value->GetDesignGlyphMetrics(&index, 1, &metrics), "glyph metrics"))
            return nullptr;
        auto advance = std::floor(metrics.advanceWidth * face->scale);
        *cached = {std::move(face), index, advance};
        return cached;
    }

    font::Request request;
    ComPtr<IDWriteFactory2> factory;
    ComPtr<IDWriteFontCollection> collection;
    ComPtr<IDWriteFontFallback> fallback;
    std::unique_ptr<UBiDi, decltype(&ubidi_close)> bidi;
    std::wstring locale;
    std::wstring family;
    std::shared_ptr<Face> primary;
    std::vector<std::shared_ptr<Face>> faces;
    std::array<Glyph, 128> ascii;
    std::unordered_map<std::uint32_t, Glyph> glyphCache;
    std::u16string arabic;
    std::u16string visual;
};

class Provider final : public font::Provider
{
public:
    explicit Provider(ComPtr<IDWriteFactory2> factory) : factory(std::move(factory)) {}

    std::unique_ptr<font::Session> create(const font::Request& request) override
    {
        auto session = std::make_unique<Session>(request, factory);
        return session->initialize() ? std::move(session) : nullptr;
    }

private:
    ComPtr<IDWriteFactory2> factory;
};
}

std::shared_ptr<font::Provider> CreateSystemFontProvider()
{
    ComPtr<IDWriteFactory2> factory;
    if (!check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf())), "factory"))
        return nullptr;
    return std::make_shared<Provider>(std::move(factory));
}
}
