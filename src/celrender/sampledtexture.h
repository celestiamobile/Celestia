// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <compare>
#include <cstddef>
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

class SamplerState : private util::NoMove
{
public:
    virtual ~SamplerState() = default;
    virtual bool isValid() const { return true; }

protected:
    SamplerState() = default;
};

// Single-level lookup tables and atlases, updated in rectangular regions.
class DataTexture : private util::NoMove
{
public:
    enum class Format { R8, RG8, RGBA16F, RGBA32F };
    struct Region
    {
        int x, y, width, height;
        // Rows padded to four bytes as in Image. Both float formats take RGBA float32.
        std::span<const std::byte> pixels;
    };

    virtual ~DataTexture() = default;
    virtual void bind(TextureSlot = {}) const = 0;
    virtual void update(const Region&) = 0;
};

class SampledTexture : private util::NoMove
{
public:
    enum class Type { Image2D, Cube, Volume };
    enum class Mipmaps { None, Supplied, Generate };

    static int maxSize();
    static bool needsRGBAExpansion(engine::PixelFormat, bool generateMipmaps);
    static void unbind(Type, TextureSlot = {});

    virtual ~SampledTexture() = default;
    virtual Type type() const = 0;
    virtual bool isSampleable() const { return true; }
    virtual void bind(TextureSlot = {}) const = 0;
    virtual void setBorderColor(Color) = 0;
    virtual void upload(const engine::Image&, Mipmaps, int face = 0) = 0;
    virtual void generateMipmaps() = 0;
    // Replace a level-zero rectangle of an R8 image with tightly packed rows.
    virtual void updateR8(int x, int y, int width, int height, std::span<const std::uint8_t>) = 0;
    virtual void uploadRGBA8(int width, int height, std::span<const std::uint8_t>) = 0;
    virtual void uploadR8Volume(int width, int height, int depth, std::span<const std::uint8_t>) = 0;
    // RGBA float32 source, stored as half floats. Image2D requires depth 1.
    virtual void uploadRGBA16F(int width, int height, int depth, std::span<const std::byte>) = 0;
};

} // namespace celestia::gpu
