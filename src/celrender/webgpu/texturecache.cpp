// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "texturecache.h"

#include <array>
#include <deque>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>

#include <celengine/texmanager.h>
#include <celengine/resourcesystem.h>
#include <celengine/virtualtexturelayout.h>
#include <celimage/image.h>
#include <celutil/filetype.h>
#include <celutil/flag.h>

#include "engineuploads.h"
#include "context.h"
#include "texture.h"
#include "virtualtexture.h"

namespace celestia::render::webgpu
{

namespace
{

std::unique_ptr<engine::Image>
decodeTexture(const engine::TextureInfo& info, bool compressionSupported, std::string& error)
{
    auto image = engine::Image::load(info.path, true);
    if (image == nullptr)
    {
        error = "Could not load WebGPU texture: " + info.path.string();
        return nullptr;
    }
    if (image->isCompressed() && (info.bumpHeight != 0 || needsDecompression(*image, compressionSupported)))
    {
        image = decompressImage(*image, error);
        if (image == nullptr)
        {
            error = info.path.string() + ": " + error;
            return nullptr;
        }
    }
    if (info.bumpHeight != 0)
    {
        image = image->computeNormalMap(info.bumpHeight, true);
        if (image == nullptr)
            error = "Could not generate WebGPU normal map: " + info.path.string();
    }
    return image;
}

} // namespace

struct TextureCache::Impl final : engine::ResourceCacheBase
{
    struct Entry
    {
        std::unique_ptr<Texture2D> texture;
        std::uint64_t lastUsed;
        std::unique_ptr<VirtualTexture> virtualTexture;
        std::filesystem::path source;
        Texture2D::Options options;
        std::string failure;
        bool loading{ false };
        bool normalInAlphaGreen{ false };
    };
    struct Ready
    {
        std::uint64_t key;
        std::unique_ptr<engine::Image> image;
        std::string error;
    };
    struct Queue
    {
        std::mutex mutex;
        std::deque<Ready> ready;
    };

    Impl(Context& value, std::shared_ptr<engine::ResourceSystem> shared) :
        context(value), sharedResources(shared != nullptr ? shared : std::make_shared<engine::ResourceSystem>(2)),
        resources(*sharedResources), drivesResources(shared == nullptr)
    {
        resources.registerCache(this);
    }
    ~Impl()
    {
        if (drivesResources)
            resources.shutdown();
        resources.unregisterCache(this);
    }

    std::size_t drainReady(std::size_t byteBudget) override
    {
        std::size_t bytes = 0;
        while (bytes < byteBudget)
        {
            Ready ready;
            {
                std::scoped_lock lock(queue->mutex);
                if (queue->ready.empty())
                    break;
                ready = std::move(queue->ready.front());
                queue->ready.pop_front();
            }
            auto found = textures.find(ready.key);
            if (found == textures.end() || !found->second.loading)
                continue;
            auto& entry = found->second;
            entry.loading = false;
            if (!ready.error.empty() || ready.image == nullptr)
            {
                entry.failure = ready.error.empty()
                    ? "WebGPU texture decoding failed: " + entry.source.string() : std::move(ready.error);
                continue;
            }
            bytes += static_cast<std::size_t>(ready.image->getSize());
            entry.texture = uploadImage(context, *ready.image, entry.options, entry.failure);
            if (entry.texture == nullptr)
                entry.failure = entry.source.string() + ": " + entry.failure;
            else
                entry.texture->m_normalInAlphaGreen = entry.normalInAlphaGreen;
        }
        return bytes;
    }

    void purgeStale(std::uint64_t graceFrames) override
    {
        std::erase_if(textures, [&](const auto& entry)
        {
            return !entry.second.loading && resources.currentFrame() - entry.second.lastUsed > graceFrames;
        });
    }

    void clear()
    {
        textures.clear();
        queue = std::make_shared<Queue>();
    }

    Context& context;
    std::shared_ptr<engine::ResourceSystem> sharedResources;
    engine::ResourceSystem& resources;
    bool drivesResources;
    std::unordered_map<std::uint64_t, Entry> textures;
    std::unique_ptr<Texture2D> white;
    std::unique_ptr<Texture2D> loadingTexture;
    std::shared_ptr<Queue> queue{ std::make_shared<Queue>() };
    const engine::TexturePaths* paths{ nullptr };
    engine::TextureResolution resolution{ engine::TextureResolution::medres };
    bool asynchronous{ false };
    unsigned int anisotropy{ 1 };
    std::size_t virtualTextureBudget{ 128 * 1024 * 1024 };
};

TextureCache::TextureCache(Context& context, std::shared_ptr<engine::ResourceSystem> resources) :
    m_impl(std::make_unique<Impl>(context, std::move(resources))) {}
TextureCache::~TextureCache() = default;

const Texture2D*
TextureCache::find(const engine::TexturePaths& paths, util::TextureHandle handle, bool clampV,
                    std::string& error, bool clampU)
{
    error.clear();
    auto& impl = *m_impl;
    if (handle == util::TextureHandle::Invalid)
    {
        if (impl.white == nullptr)
        {
            const std::array<unsigned char, 4> white{ 255, 255, 255, 255 };
            impl.white = Texture2D::create(impl.context, 1, 1, std::as_bytes(std::span(white)), {}, error);
        }
        return impl.white.get();
    }
    if (impl.paths != &paths)
    {
        impl.clear();
        impl.paths = &paths;
    }
    std::uint64_t key = static_cast<std::uint64_t>(handle) * 4 + (clampV ? 1 : 0) + (clampU ? 2 : 0);
    if (auto found = impl.textures.find(key); found != impl.textures.end())
    {
        found->second.lastUsed = impl.resources.currentFrame();
        if (found->second.virtualTexture != nullptr)
        {
            error = found->second.virtualTexture->error();
            return error.empty() ? &found->second.virtualTexture->texture() : nullptr;
        }
        if (found->second.loading)
            return impl.loadingTexture.get();
        error = found->second.failure;
        if (!error.empty())
            return nullptr;
        return found->second.texture.get();
    }
    engine::TextureInfo info;
    if (!paths.getInfo(handle, impl.resolution, info))
    {
        error = "Could not resolve a WebGPU texture path.";
        return nullptr;
    }
    Texture2D::Options options;
    options.anisotropy = static_cast<std::uint16_t>(impl.anisotropy);
    options.sRGB = impl.context.linearRendering() && info.bumpHeight == 0.0f &&
                   !util::is_set(info.flags, engine::TextureFlags::LinearColorspace);
    options.addressV = clampV ? wgpu::AddressMode::ClampToEdge : wgpu::AddressMode::Repeat;
    options.addressU = clampU ? wgpu::AddressMode::ClampToEdge : wgpu::AddressMode::Repeat;
    options.mipmaps = !util::is_set(info.flags, engine::TextureFlags::NoMipMaps);
    if (DetermineFileType(info.path) == ContentType::CelestiaTexture)
    {
        auto descriptor = engine::VirtualTextureDescriptor::load(info.path, error);
        if (!descriptor.has_value())
            return nullptr;
        auto texture = VirtualTexture::create(impl.context, impl.resources, *descriptor, options, error,
                                              impl.virtualTextureBudget);
        if (texture == nullptr)
            return nullptr;
        auto found = impl.textures.emplace(key, Impl::Entry{ nullptr, impl.resources.currentFrame(), std::move(texture) }).first;
        return &found->second.virtualTexture->texture();
    }
    bool compressionSupported = impl.context.device().HasFeature(wgpu::FeatureName::TextureCompressionBC);
    if (impl.asynchronous)
    {
        if (impl.loadingTexture == nullptr)
        {
            const std::array<unsigned char, 4> white{ 255, 255, 255, 255 };
            impl.loadingTexture = Texture2D::create(impl.context, 1, 1, std::as_bytes(std::span(white)), {}, error);
            if (impl.loadingTexture == nullptr)
                return nullptr;
            impl.loadingTexture->m_pending = true;
        }
        Impl::Entry entry{ nullptr, impl.resources.currentFrame(), nullptr };
        entry.source = info.path;
        entry.options = options;
        entry.loading = true;
        entry.normalInAlphaGreen = info.bumpHeight == 0 &&
            DetermineFileType(info.path) == ContentType::DXT5NormalMap;
        impl.textures.emplace(key, std::move(entry));
        impl.resources.submit([shared = impl.queue, key, info = std::move(info), compressionSupported]
        {
            Impl::Ready ready{ key, nullptr, {} };
            ready.image = decodeTexture(info, compressionSupported, ready.error);
            std::scoped_lock lock(shared->mutex);
            shared->ready.push_back(std::move(ready));
        });
        return impl.loadingTexture.get();
    }
    auto image = decodeTexture(info, compressionSupported, error);
    if (image == nullptr)
        return nullptr;
    auto uploaded = uploadImage(impl.context, *image, options, error);
    if (uploaded == nullptr)
    {
        error = info.path.string() + ": " + error;
        return nullptr;
    }
    uploaded->m_normalInAlphaGreen = info.bumpHeight == 0 &&
        DetermineFileType(info.path) == ContentType::DXT5NormalMap;
    auto found = impl.textures.emplace(key, Impl::Entry{ std::move(uploaded), impl.resources.currentFrame(), nullptr }).first;
    return found->second.texture.get();
}

void
TextureCache::setAnisotropy(unsigned int anisotropy)
{
    anisotropy = std::clamp(anisotropy, 1u, 16u);
    if (m_impl->anisotropy != anisotropy)
    {
        m_impl->clear();
        m_impl->anisotropy = anisotropy;
    }
}

void
TextureCache::setResolution(engine::TextureResolution resolution)
{
    if (m_impl->resolution != resolution)
    {
        m_impl->clear();
        m_impl->resolution = resolution;
    }
}

void TextureCache::beginFrame()
{
    if (m_impl->drivesResources)
    {
        m_impl->resources.beginFrame();
        m_impl->resources.drainCaches();
        m_impl->resources.purgeIfDue();
    }
}
engine::TextureResolution TextureCache::resolution() const { return m_impl->resolution; }
void TextureCache::setAsynchronous(bool enabled) { m_impl->asynchronous = enabled; }
void TextureCache::setUploadBudgetBytes(std::size_t bytes) { m_impl->resources.setUploadBudgetBytes(bytes); }
void TextureCache::setVirtualTextureBudgetBytes(std::size_t bytes)
{
    if (m_impl->virtualTextureBudget == bytes)
        return;
    std::erase_if(m_impl->textures, [](const auto& entry) { return entry.second.virtualTexture != nullptr; });
    m_impl->virtualTextureBudget = bytes;
}

void
TextureCache::purgeStale(std::uint64_t graceFrames)
{
    m_impl->purgeStale(graceFrames);
}

bool
TextureCache::prepareRegion(const Texture2D& texture, const std::array<float, 4>& bounds,
                             unsigned int pixelWidth, unsigned int pixelHeight, std::string& error)
{
    error.clear();
    if (texture.virtualMapping() == nullptr)
        return true;
    for (auto& [key, entry] : m_impl->textures)
        if (entry.virtualTexture != nullptr && &entry.virtualTexture->texture() == &texture)
            return entry.virtualTexture->prepareRegion(bounds, pixelWidth, pixelHeight, error);
    error = "Virtual texture does not belong to this WebGPU texture cache.";
    return false;
}

bool
TextureCache::prepare(const Texture2D& texture, const std::array<float, 16>& clipFromModel,
                       const std::array<float, 16>& viewFromModel,
                       const std::array<float, 4>& uvTransform, unsigned int width, unsigned int height,
                       std::string& error)
{
    error.clear();
    if (texture.virtualMapping() == nullptr)
        return true;
    for (auto& [key, entry] : m_impl->textures)
        if (entry.virtualTexture != nullptr && &entry.virtualTexture->texture() == &texture)
            return entry.virtualTexture->prepare(clipFromModel, viewFromModel, uvTransform, width, height, error);
    error = "Virtual texture does not belong to this WebGPU texture cache.";
    return false;
}

} // namespace celestia::render::webgpu
