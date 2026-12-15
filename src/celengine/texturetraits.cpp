// texturetraits.cpp
//
// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "texturetraits.h"

#include <utility>

#include <celutil/filetype.h>
#include <celutil/flag.h>
#include <celutil/logger.h>
#include "asyncresourcecache.h"
#include "remotetexture.h"

namespace celestia::engine
{

namespace
{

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

ResourcePreparation
TextureTraits::prepare(Info& info) const
{
    if (info.url.empty())
        return ResourcePreparation::Ready;
    auto cache = m_paths->remoteCache();
    if (!cache)
    {
        util::GetLogger()->error("Remote texture loading has not been enabled\n");
        return ResourcePreparation::Failed;
    }
    auto result = cache->request(info.url);
    if (result.status == RemoteTextureCache::Status::Failed)
    {
        if (result.retryable)
            return ResourcePreparation::RetryLater;
        util::GetLogger()->error("Invalid remote texture: {}\n", result.error);
        return ResourcePreparation::Failed;
    }
    if (result.status != RemoteTextureCache::Status::Ready)
        return ResourcePreparation::Pending;
    info.remoteFile = std::move(result.file);
    info.path = info.remoteFile->path;
    return ResourcePreparation::Ready;
}

std::optional<DecodedTexture>
TextureTraits::decode(const Info& info) const
{
    Texture::AddressMode addressMode;
    Texture::MipMapMode  mipMode;
    Texture::Colorspace  colorspace;
    translateFlags(info.flags, addressMode, mipMode, colorspace);

    // Virtual textures are detected by extension; their loader is file
    // parsing only (no GL), so run it here on the worker.
    if (DetermineFileType(info.path) == ContentType::CelestiaTexture)
    {
        auto vtex = LoadVirtualTexture(info.path, colorspace, m_paths->remoteCache(), !info.url.empty());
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
    const ContentType contentType = DetermineFileType(info.path);
    auto img = Image::load(info.path);
    if (img == nullptr)
        return std::nullopt;

    if (colorspace == Texture::LinearColorspace)
        img->forceLinear();

    DecodedTexture out;
    out.dxt5NormalMap = (contentType == ContentType::DXT5NormalMap &&
                         img->getFormat() == PixelFormat::DXT5);
    out.image        = std::move(img);
    out.addressMode  = addressMode;
    out.mipMode      = mipMode;
    return out;
}

bool
TextureTraits::retryDecode(const Info& info) const
{
    return info.remoteFile && m_paths->remoteCache()->invalidateIfMissing(info.remoteFile);
}

std::unique_ptr<Texture>
TextureTraits::upload(CpuData&& cpu) const
{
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
    auto tex = CreateTextureFromImage(*cpu.image, cpu.addressMode, cpu.mipMode);
    if (tex != nullptr && cpu.dxt5NormalMap)
        tex->setFormatOptions(Texture::DXT5NormalMap);
    return tex;
}

} // namespace celestia::engine
