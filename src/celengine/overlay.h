// overlay.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <locale>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>
#include <fmt/printf.h>
#include <Eigen/Core>
#include <celengine/textlayout.h>
#include <celengine/texture.h>

class Color;
class Overlay;
class Renderer;
class ImageOverlay;
#ifdef USE_FFMPEG
class VideoOverlay;
#endif

namespace celestia
{
class Rect;
namespace engine { class ScriptGraphics; }
}

class Overlay
{
 public:
    Overlay(Renderer&);
    Overlay() = delete;
    virtual ~Overlay() = default;

    virtual void begin();
    virtual void end();
    virtual void beginFrame() {}
    virtual celestia::engine::ScriptGraphics* scriptGraphics() { return nullptr; }

    void setWindowSize(int, int);
    void setFont(const std::shared_ptr<TextureFont>&);
    void setTextAlignment(celestia::engine::TextLayout::HorizontalAlignment halign);

    virtual void setColor(float r, float g, float b, float a);
    virtual void setColor(const Color& c);
    virtual void setColor(const Color& c, float a);

    void moveBy(float dx, float dy);
    void moveBy(int dx, int dy);
    void savePos();
    void restorePos();

    Renderer* getRenderer() const
    {
        return renderer;
    };

    virtual void drawRectangle(const celestia::Rect&) const;
    virtual std::unique_ptr<ImageOverlay> createImageOverlay(const std::filesystem::path&) const;
    virtual std::shared_ptr<TextureFont> loadFont(const std::filesystem::path&, std::string& error);
    virtual std::unique_ptr<Texture> loadTexture(const std::filesystem::path&, Texture::AddressMode,
                                                 Texture::MipMapMode, std::string& error);
#ifdef USE_FFMPEG
    virtual std::unique_ptr<VideoOverlay> createVideoOverlay(const std::filesystem::path&) const;
#endif

    void beginText();
    void endText();

    void print(std::string_view);

    template <typename... T>
    void print(const std::locale& loc, fmt::format_string<T...> format, T&&... args)
    {
        static_assert(sizeof...(args) > 0);
        print(fmt::format(loc, format, std::forward<T>(args)...));
    }

    template <typename... T>
    void print(fmt::format_string<T...> format, T&&... args)
    {
        static_assert(sizeof...(args) > 0);
        print(fmt::format(format, std::forward<T>(args)...));
    }

    template <typename... T>
    void printf(std::string_view format, const T&... args)
    {
        static_assert(sizeof...(args) > 0);
        print(fmt::sprintf(format, args...));
    }

 protected:
    explicit Overlay(int screenDpi);
    void beginLayout(int screenDpi);
    void flushText() const;

 private:
    int windowWidth{ 1 };
    int windowHeight{ 1 };

    std::unique_ptr<celestia::engine::TextLayout> layout{ nullptr };

    Renderer* renderer{ nullptr };

    std::vector<std::pair<float, float>> posStack;
    Eigen::Matrix4f projection;
};
