// texture.h
//
// Copyright (C) 2003-present, Celestia Development Team
// Copyright (C) 2001-2003, Chris Laurel
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <Eigen/Core>

#include <celimage/imageformats.h>
#include <celrender/sampledtexture.h>
#include <celutil/classops.h>
#include <celutil/color.h>

namespace celestia::gpu { class Device; }

namespace celestia::engine
{
void SetTextureAnisotropy(int);
int GetTextureAnisotropy();
}

struct TextureTile
{
    // Borrowed from the owning texture for the current usage interval.
    const celestia::gpu::SampledTexture* texture{ nullptr };

    void bind(celestia::gpu::TextureSlot slot = {}) const
    {
        if (texture)
            texture->bind(slot);
        else
            slot.clear2D();
    }

    float u{ 0.0f };
    float v{ 0.0f };
    float du{ 1.0f };
    float dv{ 1.0f };
};

class Texture : private celestia::util::NoCopy
{
public:
    virtual ~Texture() = default;

    virtual TextureTile getTile(int lod, int u, int v) = 0;
    virtual void bind(celestia::gpu::TextureSlot = {}) = 0;

    virtual int getLODCount() const;
    virtual int getUTileCount(int lod) const;
    virtual int getVTileCount(int lod) const;
    virtual int getWTileCount(int lod) const;
    bool isSingleTile2D() const { return getLODCount() == 1 && getUTileCount(0) == 1 && getVTileCount(0) == 1; }

    // Currently, these methods are only implemented by virtual textures; they
    // may be useful later when a more sophisticated texture management scheme
    // is implemented.
    virtual void beginUsage() {};
    virtual void endUsage() {};

    virtual void setBorderColor(Color);

    int getWidth() const;
    int getHeight() const;

    bool hasAlpha() const { return alpha; }

    /*! Identical formats may need to be treated in slightly different
     *  fashions. One (and currently the only) example is the DXT5 compressed
     *  normal map format, which is an ordinary DXT5 texture but requires some
     *  shader tricks to be used correctly.
     */
    unsigned int getFormatOptions() const;

    //! Set the format options.
    void setFormatOptions(unsigned int opts);

    using AddressMode = celestia::gpu::Sampler::AddressMode;
    using enum AddressMode;

    enum MipMapMode
    {
        DefaultMipMaps = 0,
        NoMipMaps      = 1,
    };

    // Format option flags
    enum
    {
        DXT5NormalMap = 1
    };

    enum Colorspace
    {
        DefaultColorspace = 0,
        LinearColorspace  = 1,
        sRGBColorspace    = 2
    };

protected:
    Texture(int _w, int _h, bool _alpha = false);

private:
    int width;
    int height;
    bool alpha;

    unsigned int formatOptions{ 0 };
};

namespace celestia::engine
{
std::unique_ptr<Image> LoadTextureImage(const std::filesystem::path&, const gpu::Device*,
                                        Texture::MipMapMode, DDSOptions = {});
// Run after decoding and colorspace selection, before queuing the upload.
inline constexpr std::size_t TextureExpansionBudget = 32u * 1024u * 1024u;
std::size_t TextureExpansionBytes(const Image&, Texture::MipMapMode, const gpu::Device* = nullptr);
void PrepareTextureForUpload(Image&, Texture::MipMapMode, const gpu::Device* = nullptr);
}

class ImageTexture : public Texture
{
public:
    ImageTexture(celestia::gpu::Device& device, const celestia::engine::Image& img, AddressMode, MipMapMode);
    ImageTexture(celestia::gpu::Device& device, const celestia::engine::Image&, celestia::gpu::Sampler, MipMapMode);
    const celestia::gpu::Sampler& sampler() const { return m_sampler; }

    template<typename F>
    static std::unique_ptr<ImageTexture> createProcedural(celestia::gpu::Device& device, int width, int height,
                                                          celestia::engine::PixelFormat format,
                                                          F func,
                                                          Texture::AddressMode addressMode = Texture::EdgeClamp,
                                                          Texture::MipMapMode mipMode = Texture::DefaultMipMaps);

    TextureTile getTile(int lod, int u, int v) override;
    void bind(celestia::gpu::TextureSlot = {}) override;
    void setBorderColor(Color) override;
    void updateR8(int x, int y, int w, int h, std::span<const std::uint8_t> pixels)
    {
        if (x >= 0 && y >= 0 && w > 0 && h > 0 && x <= getWidth() - w && y <= getHeight() - h)
            texture->updateR8(x, y, w, h, pixels);
    }

private:
    celestia::gpu::Sampler m_sampler;
    std::unique_ptr<celestia::gpu::SampledTexture> texture;
};

template<typename F>
std::unique_ptr<ImageTexture>
ImageTexture::createProcedural(celestia::gpu::Device& device, int width, int height,
                               celestia::engine::PixelFormat format,
                               F func,
                               Texture::AddressMode addressMode,
                               Texture::MipMapMode mipMode)
{
    celestia::engine::Image img(format, width, height);
    const auto fwidth = static_cast<float>(width);
    const auto fheight = static_cast<float>(height);
    for (int y = 0; y < height; ++y)
    {
        float v = (static_cast<float>(y) + 0.5f) / fheight * 2 - 1;
        std::byte* ptr = img.getPixelRow(y);
        for (int x = 0; x < width; ++x)
        {
            float u = (static_cast<float>(x) + 0.5f) / fwidth * 2 - 1;
            func(u, v, ptr);
            ptr += img.getComponents();
        }
    }

    return std::make_unique<ImageTexture>(device, img, addressMode, mipMode);
}

class TiledTexture : public Texture
{
public:
    TiledTexture(celestia::gpu::Device& device, const celestia::engine::Image& img, int _uSplit, int _vSplit, MipMapMode);

    TextureTile getTile(int lod, int u, int v) override;
    void bind(celestia::gpu::TextureSlot = {}) override;
    void setBorderColor(Color) override;

    int getUTileCount(int lod) const override;
    int getVTileCount(int lod) const override;

private:
    int uSplit;
    int vSplit;
    std::vector<std::unique_ptr<celestia::gpu::SampledTexture>> tiles;
};

class CubeMap : public Texture
{
public:
    CubeMap(celestia::gpu::Device&, std::span<const celestia::engine::Image, 6>);

    template<typename F>
    static std::unique_ptr<CubeMap> createProcedural(celestia::gpu::Device& device, int size,
                                                     celestia::engine::PixelFormat format,
                                                     F func);

    TextureTile getTile(int lod, int u, int v) override;
    void bind(celestia::gpu::TextureSlot = {}) override;
    void setBorderColor(Color) override;

private:
    static Eigen::Vector3f cubeVector(int face, float s, float t);

    std::unique_ptr<celestia::gpu::SampledTexture> texture;
};

template<typename F>
std::unique_ptr<CubeMap>
CubeMap::createProcedural(celestia::gpu::Device& device, int size, celestia::engine::PixelFormat format, F func)
{
    using celestia::engine::Image;
    std::array<Image, 6> faces
    {
        Image(format, size, size), Image(format, size, size), Image(format, size, size),
        Image(format, size, size), Image(format, size, size), Image(format, size, size),
    };

    const auto fsize = static_cast<float>(size);
    for (int i = 0; i < 6; ++i)
    {
        Image& face = faces[i];
        for (int y = 0; y < size; ++y)
        {
            float t = (static_cast<float>(y) + 0.5f) / fsize * 2 - 1;
            std::byte* ptr = face.getPixelRow(y);
            for (int x = 0; x < size; ++x)
            {
                float s = (static_cast<float>(x) + 0.5f) / fsize * 2 - 1;
                Eigen::Vector3f v = cubeVector(i, s, t);
                func(v.x(), v.y(), v.z(), ptr);
                ptr += face.getComponents();
            }
        }
    }

    return std::make_unique<CubeMap>(device, faces);
}

std::unique_ptr<Texture>
LoadTextureFromFile(celestia::gpu::Device& device, const std::filesystem::path& filename,
                    Texture::AddressMode addressMode = Texture::EdgeClamp,
                    Texture::MipMapMode mipMode = Texture::DefaultMipMaps,
                    Texture::Colorspace colorspace = Texture::DefaultColorspace);

std::unique_ptr<Texture>
LoadHeightMapFromFile(celestia::gpu::Device& device, const std::filesystem::path& filename,
                      float height,
                      Texture::AddressMode addressMode = Texture::EdgeClamp);

// Build a GL texture from a decoded Image. This is the only GL step, so it
// must run on the render thread; the decode (Image::load) can run on a worker.
std::unique_ptr<Texture>
CreateTextureFromImage(celestia::gpu::Device& device, const celestia::engine::Image& img,
                       Texture::AddressMode addressMode,
                       Texture::MipMapMode mipMode);
