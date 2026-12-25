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

#include <celrender/capabilities.h>
#include <celrender/device.h>
#include <celutil/filetype.h>
#include <celutil/flag.h>
#include <celutil/logger.h>
#include "gltftexture.h"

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

bool DecodedTexture::reserveExpansion(std::size_t bytes)
{
    // Allow one oversized image to make progress.
    const auto previous = stagedBytes.fetch_add(bytes, std::memory_order_relaxed);
    if (previous && previous + bytes > 32 * 1024 * 1024)
    {
        stagedBytes.fetch_sub(bytes, std::memory_order_relaxed);
        return false;
    }
    expansion = std::make_unique<Expansion>(bytes);
    return true;
}

void DecodedTexture::prepare(Image& pixels, Texture::MipMapMode mode, const gpu::Device* device)
{
    // Under pressure leave compact RGB sources for just-in-time expansion.
    const auto bytes = TextureExpansionBytes(pixels, mode, device);
    if (bytes && reserveExpansion(bytes))
        PrepareTextureForUpload(pixels, mode, device);
}

bool TextureTraits::getInfo(Handle handle, Info& out) const
{
    if (!m_paths->getInfo(handle, effectiveResolution(), out))
        return false;
    out.linearRendering = gpu::sRGBRendering();
    out.device = m_system ? m_system->deviceIfBound() : nullptr;
    return true;
}

std::optional<DecodedTexture>
TextureTraits::decode(const Info& info) const
{
    std::optional<gpu::ScopedLinearRendering> rendering;
    if (info.linearRendering)
        rendering.emplace(*info.linearRendering);

    if (util::is_set(info.flags, TextureFlags::HeightMap))
    {
        DecodedTexture out;
        out.terrain = TerrainData::load(info.path, info.regions);
        if (!out.terrain || !out.terrain->fitsTextureLimit(info.device))
            return std::nullopt;
        out.prepare(*out.terrain->image, Texture::NoMipMaps, info.device);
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
        auto img = Image::loadPixels(info.path);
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
    const auto* device = info.device;
    DecodedTexture out;
    auto img = gltf ? decodeGltfImage(info) : LoadTextureImage(info.path, device, mipMode, {
        .oversize = mesh ? DDSOversize::Resize : DDSOversize::Tile,
    });
    if (img == nullptr)
        return std::nullopt;

    // glTF assigns the transfer function by material slot, not PNG metadata.
    const bool dxt5NormalMap = contentType == ContentType::DXT5NormalMap;
    if (dxt5NormalMap || colorspace == Texture::LinearColorspace)
        img->forceLinear();
    else if (gltf)
        img->forceSRGB();

    if (mesh)
    {
        img = fitMeshTexture(std::move(img), device ? device->maxTextureSize() : gpu::SampledTexture::maxSize());
        if (!img)
            return std::nullopt;
    }

    out.prepare(*img, mipMode, device);
    if (gltf)
        out.meshSampler = info.gltf.sampler;
    // The alpha/green encoding survives software decompression and resizing.
    out.dxt5NormalMap = dxt5NormalMap;
    out.image        = std::move(img);
    out.addressMode  = addressMode;
    out.mipMode      = mipMode;
    return out;
}

std::unique_ptr<Texture>
TextureTraits::upload(CpuData&& cpu) const
{
    if (!m_system)
        return nullptr;

    if (cpu.terrain)
        return cpu.terrain->upload(*m_system);

    // Virtual textures were fully built on the worker. Attach to the
    // ResourceSystem here (render thread) so they get per-frame ticks, then
    // hand off the pointer.
    if (cpu.virtualTexture != nullptr)
    {
        if (auto* vt = dynamic_cast<VirtualTexture*>(cpu.virtualTexture.get()))
            vt->attachToResourceSystem(*m_system);
        return std::move(cpu.virtualTexture);
    }

    if (cpu.image == nullptr)
        return nullptr;

    std::unique_ptr<Texture> tex;
    if (cpu.meshSampler)
    {
        tex = std::make_unique<ImageTexture>(m_system->device(), *cpu.image, *cpu.meshSampler, cpu.mipMode);
        const auto* texture = tex->getTile(0, 0, 0).texture;
        if (!texture || !texture->isSampleable())
            return nullptr;
    }
    else
    {
        tex = CreateTextureFromImage(m_system->device(), *cpu.image, cpu.addressMode, cpu.mipMode);
    }
    if (tex != nullptr && cpu.dxt5NormalMap)
        tex->setFormatOptions(Texture::DXT5NormalMap);
    return tex;
}

} // namespace celestia::engine
