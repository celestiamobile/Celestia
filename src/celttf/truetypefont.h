// truetypefont.h
//
// Copyright (C) 2019-2022, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <optional>
#include <filesystem>
#include <string_view>

#include <Eigen/Core>
#include "fontatlas.h"


class Renderer;
class TextureFont;

std::shared_ptr<TextureFont>
LoadTextureFont(const Renderer*, const std::filesystem::path&, std::optional<int> index = std::nullopt, std::optional<int> size = std::nullopt);

struct TextureFontPrivate;
class TextureFont
{
public:
    constexpr static int kDefaultSize = celestia::ttf::DefaultFontSize;

    TextureFont(const Renderer *);
    TextureFont() = delete;
    virtual ~TextureFont();
    TextureFont(const TextureFont &) = delete;
    TextureFont(TextureFont &&)      = default;
    TextureFont &operator=(const TextureFont &) = delete;
    TextureFont &operator=(TextureFont &&) = default;

    virtual void setMVPMatrices(const Eigen::Matrix4f &p,
                        const Eigen::Matrix4f &m = Eigen::Matrix4f::Identity());

    virtual std::pair<float, float> render(std::u16string_view line, float xoffset = 0.0f, float yoffset = 0.0f) const;

    virtual int getWidth(std::u16string_view) const;
    virtual int getHeight() const;

    virtual int getMaxAscent() const;
    virtual void setMaxAscent(int);
    virtual int getMaxDescent() const;
    virtual void setMaxDescent(int);

    virtual void bind();
    virtual void unbind();
    virtual void flush();
    virtual bool update();

protected:
    struct BackendTag {};
    explicit TextureFont(BackendTag);

private:
    std::unique_ptr<TextureFontPrivate> impl;

    friend std::shared_ptr<TextureFont>
    LoadTextureFont(const Renderer*, const std::filesystem::path&, std::optional<int>, std::optional<int>);
};
