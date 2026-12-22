// texturetraits.cpp
//
// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "texturetraits.h"

#include <atomic>
#include <utility>

#include <celutil/filetype.h>
#include <celutil/flag.h>
#include <celutil/logger.h>
#include "gltftexture.h"
#include "glsupport.h"

namespace celestia::engine
{

namespace
{

std::atomic_size_t stagedBytes{ 0 };

// Translate SSC TextureFlags into the lower-level ImageTexture/TiledTexture
// enums. Mirrors the legacy LoadTexture() in texmanager.cpp.
void
translateFlags(TextureFlags flags,
               Texture::AddressMode& addressMode,
               Texture::MipMapMode& mipMode,
               Texture::Colorspace& colorspace)
{
    addressMode = Texture::EdgeClamp;
    mipMode     = Texture::DefaultMipMaps;
    colorspace  = Texture::DefaultColorspace;

    if (util::is_set(flags, TextureFlags::WrapTexture))
        addressMode = Texture::Wrap;
    else if (util::is_set(flags, TextureFlags::BorderClamp))
        addressMode = Texture::BorderClamp;

    if (util::is_set(flags, TextureFlags::NoMipMaps))
        mipMode = Texture::NoMipMaps;

    if (util::is_set(flags, TextureFlags::LinearColorspace))
        colorspace = Texture::LinearColorspace;
}

} // namespace

DecodedTexture::Expansion::~Expansion()
{
    stagedBytes.fetch_sub(bytes, std::memory_order_relaxed);
}

void DecodedTexture::prepare(Image& pixels, Texture::MipMapMode mode)
{
    const auto bytes = TextureExpansionBytes(pixels, mode);
    if (!bytes)
        return;

    // Allow one oversized image. Under pressure keep the compact source and
    // let the direct upload worker expand it just in time instead of queueing it.
    const auto previous = stagedBytes.fetch_add(bytes, std::memory_order_relaxed);
    if (previous && previous + bytes > 32 * 1024 * 1024)
    {
        stagedBytes.fetch_sub(bytes, std::memory_order_relaxed);
        return;
    }
    expansion = std::make_unique<Expansion>(bytes);
    PrepareTextureForUpload(pixels, mode);
}

std::optional<DecodedTexture>
TextureTraits::decode(const Info& info) const
{
    if (util::is_set(info.flags, TextureFlags::HeightMap))
    {
        DecodedTexture out;
        out.terrain = TerrainData::load(info.path, info.regions);
        if (!out.terrain || !out.terrain->fitsTextureLimit())
            return std::nullopt;
        out.prepare(*out.terrain->image, Texture::NoMipMaps);
        return out;
    }

    Texture::AddressMode addressMode;
    Texture::MipMapMode  mipMode;
    Texture::Colorspace  colorspace;
    translateFlags(info.flags, addressMode, mipMode, colorspace);
    const bool mesh = util::is_set(info.flags, TextureFlags::Mesh);

    // Virtual textures are detected by extension; their loader is file
    // parsing only (no GL), so run it here on the worker.
    const bool gltf = info.gltf.type != ContentType::Unknown;
    const ContentType contentType = gltf ? info.gltf.type : DetermineFileType(info.path);
    if (contentType == ContentType::CelestiaTexture)
    {
        if (mesh)
        {
            util::GetLogger()->warn("Virtual textures are not supported on meshes: {}\n", info.path);
            return std::nullopt;
        }
        auto vtex = LoadVirtualTexture(info.path, colorspace);
        if (vtex == nullptr)
            return std::nullopt;

        DecodedTexture out;
        out.virtualTexture = std::move(vtex);
        return out;
    }

    // Bump map: load image and compute the normal map, both on the worker.
    if (info.bumpHeight != 0.0f)
    {
        auto img = Image::load(info.path);
        if (img == nullptr)
            return std::nullopt;

        img->forceLinear();
        auto normalMap = img->computeNormalMap(info.bumpHeight,
                                               addressMode == Texture::Wrap);
        if (normalMap == nullptr)
            return std::nullopt;

        DecodedTexture out;
        out.image        = std::move(normalMap);
        out.addressMode  = addressMode;
        out.mipMode      = Texture::DefaultMipMaps;
        out.dxt5NormalMap = false;
        return out;
    }

    // Ordinary raster texture.
    auto img = gltf ? decodeGltfImage(info) : Image::load(info.path);
    if (img == nullptr)
        return std::nullopt;

    // glTF assigns the transfer function by material slot, not PNG metadata.
    if (colorspace == Texture::LinearColorspace)
        img->forceLinear();
    else if (gltf)
        img->forceSRGB();

    if (mesh)
    {
        img = fitMeshTexture(std::move(img), gl::maxTextureSize);
        if (!img)
            return std::nullopt;
    }

    DecodedTexture out;
    out.prepare(*img, mipMode);
    if (gltf)
        out.meshSampler = info.gltf.sampler;
    out.dxt5NormalMap = (contentType == ContentType::DXT5NormalMap &&
                         img->getFormat() == PixelFormat::DXT5);
    out.image        = std::move(img);
    out.addressMode  = addressMode;
    out.mipMode      = mipMode;
    return out;
}

std::unique_ptr<Texture>
TextureTraits::upload(CpuData&& cpu) const
{
    if (cpu.terrain)
        return cpu.terrain->upload(m_system);

    // Virtual textures were fully built on the worker. Attach to the
    // ResourceSystem here (render thread) so they get per-frame ticks, then
    // hand off the pointer.
    if (cpu.virtualTexture != nullptr)
    {
        if (m_system != nullptr)
        {
            if (auto* vt = dynamic_cast<VirtualTexture*>(cpu.virtualTexture.get()))
                vt->attachToResourceSystem(*m_system);
        }
        return std::move(cpu.virtualTexture);
    }

    if (cpu.image == nullptr)
        return nullptr;

    // CreateTextureFromImage does the GL allocation — the only step that
    // must run on the render thread.
    if (cpu.meshSampler)
    {
        auto tex = std::make_unique<ImageTexture>(*cpu.image, cpu.addressMode, cpu.mipMode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, cpu.meshSampler->wrapS);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, cpu.meshSampler->wrapT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, cpu.meshSampler->minFilter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, cpu.meshSampler->magFilter);
        return tex;
    }
    auto tex = CreateTextureFromImage(*cpu.image, cpu.addressMode, cpu.mipMode);
    if (tex != nullptr && cpu.dxt5NormalMap)
        tex->setFormatOptions(Texture::DXT5NormalMap);
    return tex;
}

} // namespace celestia::engine
