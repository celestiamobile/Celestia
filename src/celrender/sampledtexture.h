// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <compare>
#include <cstdint>
#include <memory>
#include <span>

#include <celrender/texturebinding.h>
#include <celutil/classops.h>

class Color;

namespace celestia::engine
{
class Image;
enum class PixelFormat;
}

namespace celestia::gpu
{

struct Sampler
{
    enum class AddressMode { Wrap, BorderClamp, EdgeClamp, Mirror };
    enum class Filter { Nearest, Linear };
    enum class MipFilter { None, Nearest, Linear };

    AddressMode wrapS{ AddressMode::Wrap };
    AddressMode wrapT{ AddressMode::Wrap };
    Filter minFilter{ Filter::Linear };
    Filter magFilter{ Filter::Linear };
    MipFilter mipFilter{ MipFilter::Linear };
    int anisotropy{ 1 };

    auto operator<=>(const Sampler&) const = default;
};

class SampledTexture : private util::NoMove
{
public:
    enum class Type { Image2D, Cube };
    enum class Mipmaps { None, Supplied, Generate };

    static std::unique_ptr<SampledTexture> create(Type, const Sampler&);
    static int maxSize();
    static bool needsRGBAExpansion(engine::PixelFormat, bool generateMipmaps);
    static void unbind(Type, TextureSlot = {});

    virtual ~SampledTexture() = default;
    virtual void bind(TextureSlot = {}) const = 0;
    virtual void setBorderColor(Color) = 0;
    virtual void upload(const engine::Image&, Mipmaps, int face = 0) = 0;
    virtual void generateMipmaps() = 0;
    virtual void uploadRGBA8(int width, int height, std::span<const std::uint8_t>) = 0;
};

} // namespace celestia::gpu
