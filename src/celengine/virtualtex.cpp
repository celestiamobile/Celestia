// virtualtex.cpp
//
// Copyright (C) 2003, Chris Laurel
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.


#include "virtualtex.h"
#include "remotetexture.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

#include <fmt/format.h>

#include <celutil/filetype.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celutil/parser.h>
#include <celutil/tokenizer.h>

namespace util = celestia::util;

using celestia::util::GetLogger;
using celestia::engine::Image;

namespace
{

constexpr int MaxResolutionLevels = 13;
// Bound the minimum grid to 32 x 16 tiles even when the entire body is visible.
constexpr unsigned int MaxRemoteBaseSplit = 4;
constexpr unsigned int MaxBaseSplit =
    std::numeric_limits<int>::digits - MaxResolutionLevels - 1;

constexpr bool
isPow2(int x)
{
    return ((x & (x - 1)) == 0);
}

std::unique_ptr<VirtualTexture>
CreateVirtualTexture(const util::AssociativeArray* texParams,
                     const std::filesystem::path& path,
                     Texture::Colorspace colorspace,
                     std::shared_ptr<celestia::engine::RemoteTextureCache> remoteCache,
                     bool remoteDescriptor,
                     bool validatingRemote)
{
    const std::string* imageDirectory = texParams->getString("ImageDirectory");
    if (imageDirectory == nullptr)
    {
        GetLogger()->error("ImageDirectory missing in virtual texture.\n");
        return nullptr;
    }

    std::optional<double> baseSplit = texParams->getNumber<double>("BaseSplit");
    if (!baseSplit.has_value() ||
        *baseSplit < 0.0 ||
        *baseSplit > MaxBaseSplit ||
        *baseSplit != std::floor(*baseSplit))
    {
        GetLogger()->error("BaseSplit in virtual texture missing or has bad value\n");
        return nullptr;
    }

    std::optional<double> tileSize = texParams->getNumber<double>("TileSize");
    if (!tileSize.has_value())
    {
        GetLogger()->error("TileSize is missing from virtual texture\n");
        return nullptr;
    }

    auto baseSplitValue = static_cast<unsigned int>(*baseSplit);
    if (auto maxTileSize = std::numeric_limits<int>::max() >> (baseSplitValue + 1);
        *tileSize != std::floor(*tileSize) ||
        *tileSize < 64.0 ||
        *tileSize > maxTileSize ||
        !isPow2(static_cast<int>(*tileSize)))
    {
        GetLogger()->error("Virtual texture tile size must be a power of two >= 64\n");
        return nullptr;
    }

    std::string tileType = "dds";
    if (const std::string* tileTypeVal = texParams->getString("TileType"); tileTypeVal != nullptr)
    {
        tileType = *tileTypeVal;
    }

    std::string tilePrefix = "tx_";
    if (const std::string* tilePrefixVal = texParams->getString("TilePrefix"); tilePrefixVal != nullptr)
    {
        tilePrefix = *tilePrefixVal;
    }

    const bool remote = celestia::engine::IsHttpTextureSource(*imageDirectory);
    if (remote)
    {
        const auto levels = texParams->getNumber<double>("Levels");
        // The sphere renderer can split at most 8192 ways (2^13).
        if (!levels || baseSplitValue > MaxRemoteBaseSplit || baseSplitValue + *levels > MaxResolutionLevels ||
            *levels != std::floor(*levels) || *levels < 1 ||
            !celestia::engine::IsValidHttpTextureUrl(*imageDirectory) ||
            imageDirectory->find_first_of("?#") != std::string::npos ||
            tilePrefix.find_first_of("# ") != std::string::npos ||
            !util::U8FileName(tilePrefix + "0_0").has_value() ||
            !util::U8FileName("tile." + tileType).has_value() ||
            (tileType != "png" && tileType != "jpg" && tileType != "jpeg" &&
             tileType != "dds" && tileType != "dxt5nm" && tileType != "bmp"
#ifdef USE_LIBAVIF
             && tileType != "avif"
#endif
            ))
        {
            GetLogger()->error("Remote virtual texture needs BaseSplit <= 4, positive Levels with BaseSplit + Levels <= 13, valid tile names, and an HTTP directory without a query\n");
            return nullptr;
        }
        if (!remoteCache && !validatingRemote)
        {
            GetLogger()->error("Remote virtual texture loading has not been enabled\n");
            return nullptr;
        }
        return std::make_unique<VirtualTexture>(std::filesystem::path{}, baseSplitValue,
            static_cast<unsigned int>(*tileSize), tilePrefix, tileType, colorspace,
            std::move(remoteCache), *imageDirectory, static_cast<unsigned int>(*levels));
    }
    if (remoteDescriptor)
    {
        // A downloaded descriptor must not resolve paths into the local cache
        // or filesystem. Absolute tile URLs also avoid redirect-base ambiguity.
        GetLogger()->error("Downloaded virtual texture requires an absolute HTTP(S) ImageDirectory\n");
        return nullptr;
    }

    // if absolute directory notation for ImageDirectory used,
    // don't prepend the current add-on path.
    std::filesystem::path directory(*imageDirectory);

    if (directory.is_relative())
        directory = path / directory;
    return std::make_unique<VirtualTexture>(directory,
                                            baseSplitValue,
                                            static_cast<unsigned int>(*tileSize),
                                            tilePrefix,
                                            tileType,
                                            colorspace);
}


std::unique_ptr<VirtualTexture>
LoadVirtualTexture(std::istream& in, const std::filesystem::path& path, Texture::Colorspace colorspace,
                   std::shared_ptr<celestia::engine::RemoteTextureCache> remoteCache,
                   bool remoteDescriptor,
                   bool validatingRemote = false)
{
    util::Tokenizer tokenizer(in);
    util::Parser parser(&tokenizer);

    tokenizer.nextToken();
    if (auto tokenValue = tokenizer.getNameValue(); tokenValue != "VirtualTexture")
    {
        return nullptr;
    }

    // Downloaded descriptors contain one group of scalar fields.
    const util::Value texParamsValue = remoteDescriptor ? parser.readValue(1) : parser.readValue();
    const util::AssociativeArray* texParams = texParamsValue.getHash();
    if (texParams == nullptr)
    {
        GetLogger()->error("Error parsing virtual texture\n");
        return nullptr;
    }

    return CreateVirtualTexture(texParams, path, colorspace, std::move(remoteCache), remoteDescriptor, validatingRemote);
}

} // end unnamed namespace


// Virtual textures are composed of tiles that are loaded from the hard drive
// as they become visible.  Hidden tiles may be evicted from graphics memory
// to make room for other tiles when they become visible.
//
// The virtual texture consists of one or more levels of detail.  Each level
// of detail is twice as wide and twice as high as the previous one, therefore
// having four times as many tiles.  The height and width of each LOD must be
// a power of two, with width = 2 * height.  The baseSplit determines the
// number of tiles at the lowest LOD.  It is the log base 2 of the width in
// tiles of LOD zero.  Though it's not required

VirtualTexture::VirtualTexture(const std::filesystem::path& _tilePath,
                               unsigned int _baseSplit,
                               unsigned int _tileSize,
                               const std::string& _tilePrefix,
                               const std::string& _tileType,
                               Colorspace _colorspace,
                               std::shared_ptr<celestia::engine::RemoteTextureCache> remoteCache,
                               std::string remoteUrl,
                               unsigned int remoteLevels) :
    Texture(_tileSize << (_baseSplit + 1), _tileSize << _baseSplit),
    tilePath(_tilePath),
    tilePrefix(_tilePrefix),
    baseSplit(_baseSplit),
    colorspace(_colorspace),
    m_remoteCache(std::move(remoteCache)),
    m_remoteUrl(std::move(remoteUrl))
{
    assert(_tileSize != 0 && isPow2(_tileSize));
    tileExt = fmt::format(".{:s}", _tileType);
    if (m_remoteUrl.empty())
        populateTileTree();
    else
    {
        if (m_remoteUrl.back() != '/')
            m_remoteUrl += '/';
        nResolutionLevels = baseSplit + remoteLevels;
    }

    if (DetermineFileType(tileExt, true) == ContentType::DXT5NormalMap)
        setFormatOptions(Texture::DXT5NormalMap);
}

VirtualTexture::~VirtualTexture()
{
    // Unregister first so we stop getting per-frame ticks. In-flight workers
    // still hold m_queue via shared_ptr; their payloads are dropped once the
    // last reference goes away.
    if (m_system != nullptr)
        m_system->unregisterCache(this);
}

void
VirtualTexture::attachToResourceSystem(celestia::engine::ResourceSystem& system)
{
    assert(m_system == nullptr);
    m_system = &system;
    m_system->registerCache(this);
}


TextureTile
VirtualTexture::getTile(int lod, int u, int v)
{
    assert(m_system != nullptr);
    tilesRequested++;

    lod += baseSplit;

    if (lod < 0 || (unsigned int) lod >= nResolutionLevels ||
        u < 0 || u >= (2 << lod) ||
        v < 0 || v >= (1 << lod))
    {
        return TextureTile(0);
    }

    if (!m_remoteUrl.empty())
    {
        for (unsigned int level = baseSplit; level <= static_cast<unsigned int>(lod); ++level)
        {
            const auto tileU = static_cast<unsigned int>(u) >> (lod - level);
            const auto tileV = static_cast<unsigned int>(v) >> (lod - level);
            if (!findTile(level, tileU, tileV))
                addTileToTree(std::make_unique<Tile>(), level, tileU, tileV);
        }
    }

    // Walk the quadtree toward (lod, u, v), tracking the deepest existing
    // tile and the deepest one that's already Loaded.
    const TileQuadtreeNode* node = &tileTree[u >> lod];
    Tile* deepestExisting = node->tile.get();
    unsigned int deepestExistingLOD = 0;
    Tile* bestResident = nullptr;
    unsigned int bestResidentLOD = 0;
    bool remotePending = false;

    auto consider = [&](Tile* t, unsigned int n)
    {
        if (t == nullptr)
            return;
        if (!m_remoteUrl.empty())
            t->lastUsedFrame = m_system->currentFrame();
        deepestExisting    = t;
        deepestExistingLOD = n;
        if (t->state == TileState::Loaded)
        {
            bestResident    = t;
            bestResidentLOD = n;
        }
        else if (!m_remoteUrl.empty() && !remotePending && t->state == TileState::NotLoaded)
        {
            // Prefer coarse tiles, but skip unavailable ancestors during retry backoff.
            remotePending = requestTile(t, n, static_cast<unsigned int>(u) >> (lod - n),
                                        static_cast<unsigned int>(v) >> (lod - n));
        }
    };
    consider(deepestExisting, 0);

    for (int n = 0; n < lod; n++)
    {
        unsigned int mask = 1 << (lod - n - 1);
        unsigned int child = (((v & mask) << 1) | (u & mask)) >> (lod - n - 1);
        if (!node->children[child])
            break;

        node = node->children[child].get();
        consider(node->tile.get(), n + 1);
    }

    // No tile exists here at all - transparent.
    if (deepestExisting == nullptr)
        return TextureTile(0);

    // Kick off the async load if it hasn't been requested (or was evicted).
    if (m_remoteUrl.empty() && deepestExisting->state == TileState::NotLoaded)
    {
        unsigned int tileU = u >> (lod - deepestExistingLOD);
        unsigned int tileV = v >> (lod - deepestExistingLOD);
        requestTile(deepestExisting, deepestExistingLOD, tileU, tileV);
    }

    // While it decodes, fall back to the coarsest resident ancestor.
    if (bestResident == nullptr)
        return TextureTile(0);

    bestResident->lastUsedFrame = m_system->currentFrame();

    float texU = 0.0f;
    float texV = 0.0f;
    float texDU = 1.0f;
    float texDV = 1.0f;

    unsigned int lodDiff = lod - bestResidentLOD;
    texDU = texDV = 1.0f / (float) (1 << lodDiff);
    texU = (u & ((1 << lodDiff) - 1)) * texDU;
    texV = (v & ((1 << lodDiff) - 1)) * texDV;

    return TextureTile(bestResident->tex->getName(), texU, texV, texDU, texDV);
}


void
VirtualTexture::bind()
{
    // Treating a virtual texture like an ordinary one will not work; this is a
    // weakness in the class hierarchy.
}


int
VirtualTexture::getLODCount() const
{
    return nResolutionLevels - baseSplit;
}


int
VirtualTexture::getUTileCount(int lod) const
{
    return 2 << (lod + baseSplit);
}


int
VirtualTexture::getVTileCount(int lod) const
{
    return 1 << (lod + baseSplit);
}


void
VirtualTexture::beginUsage()
{
    ticks++;
    tilesRequested = 0;
}


void
VirtualTexture::endUsage()
{
}


bool
VirtualTexture::requestTile(Tile* tile, unsigned int lod, unsigned int u, unsigned int v)
{
    assert(tile != nullptr);
    assert(tile->state == TileState::NotLoaded);
    assert(m_system != nullptr);

    unsigned int diskLod = lod - baseSplit;
    auto filename = util::U8Path(fmt::format("{}{}_{}", tilePrefix, u, v));
    filename += tileExt;
    auto path = tilePath / fmt::format("level{:d}", diskLod) / filename;
    std::shared_ptr<const celestia::engine::RemoteTextureCache::File> remoteFile;
    if (!m_remoteUrl.empty())
    {
        auto url = fmt::format("{}level{}/{}{}_{}{}", m_remoteUrl, diskLod, tilePrefix, u, v,
                               util::PathToString(tileExt));
        auto result = m_remoteCache->request(url, diskLod, celestia::engine::RemoteTextureCache::Kind::Tile);
        if (result.status == celestia::engine::RemoteTextureCache::Status::Failed && !result.retryable)
        {
            GetLogger()->error("Invalid remote tile source: {}\n", result.error);
            tile->state = TileState::Failed;
        }
        if (result.status != celestia::engine::RemoteTextureCache::Status::Ready)
            return result.status == celestia::engine::RemoteTextureCache::Status::Pending;
        remoteFile = std::move(result.file);
        path = remoteFile->path;
    }
    tile->state = TileState::Loading;

    // Capture the queue by shared_ptr so an in-flight worker can outlive this
    // VirtualTexture; no raw VirtualTexture* is captured.
    auto queue = m_queue;
    Colorspace cs = colorspace;
    m_system->submit([queue, path = std::move(path), remoteFile = std::move(remoteFile),
                      cache = m_remoteCache, lod, u, v, cs]()
    {
        ReadyTile ready;
        ready.lod = lod;
        ready.u = u;
        ready.v = v;
        ready.image = celestia::engine::Image::load(path);
        ready.decoded = ready.image != nullptr;
        if (!ready.decoded && remoteFile)
            ready.retry = cache->invalidateIfMissing(remoteFile);
        if (ready.decoded && cs == Texture::Colorspace::LinearColorspace)
            ready.image->forceLinear();

        std::scoped_lock lock(queue->mutex);
        queue->ready.push_back(std::move(ready));
    });
    return true;
}


VirtualTexture::Tile*
VirtualTexture::findTile(unsigned int lod, unsigned int u, unsigned int v) const noexcept
{
    const TileQuadtreeNode* node = &tileTree[u >> lod];
    for (unsigned int i = 0; i < lod; i++)
    {
        unsigned int mask = 1 << (lod - i - 1);
        unsigned int child = (((v & mask) << 1) | (u & mask)) >> (lod - i - 1);
        if (!node->children[child])
            return nullptr;
        node = node->children[child].get();
    }
    return node->tile.get();
}


std::size_t
VirtualTexture::drainReady(std::size_t byteBudget)
{
    assert(m_system != nullptr);

    std::size_t bytes = 0;
    while (bytes < byteBudget)
    {
        ReadyTile ready;
        {
            std::scoped_lock lock(m_queue->mutex);
            if (m_queue->ready.empty())
                break;
            ready = std::move(m_queue->ready.front());
            m_queue->ready.pop_front();
        }

        Tile* tile = findTile(ready.lod, ready.u, ready.v);
        // Drop the result if the tile was evicted or the node is gone.
        if (tile == nullptr || tile->state != TileState::Loading)
            continue;

        if (!ready.decoded || !ready.image)
        {
            tile->state = ready.retry ? TileState::NotLoaded : TileState::Failed;
            continue;
        }

        if (!isPow2(ready.image->getWidth()) || !isPow2(ready.image->getHeight()))
        {
            tile->state = TileState::Failed;
            continue;
        }

        unsigned int diskLod = ready.lod - baseSplit;
        MipMapMode mipMapMode = diskLod == 0 ? DefaultMipMaps : NoMipMaps;
        tile->tex = std::make_unique<ImageTexture>(*ready.image, EdgeClamp, mipMapMode);
        tile->state = TileState::Loaded;
        tile->lastUsedFrame = m_system->currentFrame();
        bytes += static_cast<std::size_t>(ready.image->getSize());
    }
    return bytes;
}


bool
VirtualTexture::purgeTreeRecursive(TileQuadtreeNode& node,
                                   std::uint64_t now,
                                   std::uint64_t graceFrames)
{
    // Recurse first so we know whether any finer descendant is still resident.
    bool subtreeLoaded = false;
    for (auto& child : node.children)
    {
        if (!child)
            continue;
        if (purgeTreeRecursive(*child, now, graceFrames))
            subtreeLoaded = true;
        else if (!m_remoteUrl.empty())
            child.reset();
    }

    // Remote nodes are recreated on demand; keep recent requests and pending decodes.
    if (!m_remoteUrl.empty())
        return subtreeLoaded || (node.tile && (node.tile->state == TileState::Loading ||
                                               now - node.tile->lastUsedFrame <= graceFrames));

    if (node.tile && node.tile->state == TileState::Loaded)
    {
        // Keep a coarser tile while a finer descendant is still loaded: it's a
        // cheap fallback and avoids blank tiles when zooming back out.
        if (!subtreeLoaded && (now - node.tile->lastUsedFrame) > graceFrames)
        {
            // Drop the GPU texture; reset so a later getTile() reloads from disk.
            node.tile->tex.reset();
            node.tile->state = TileState::NotLoaded;
        }
        else
        {
            subtreeLoaded = true;
        }
    }

    return subtreeLoaded;
}


void
VirtualTexture::purgeStale(std::uint64_t graceFrames)
{
    assert(m_system != nullptr);
    std::uint64_t now = m_system->currentFrame();
    for (auto& root : tileTree)
    {
        if (!purgeTreeRecursive(root, now, graceFrames) && !m_remoteUrl.empty())
            root.tile.reset();
    }
}


void VirtualTexture::populateTileTree()
{
    // Count the number of resolution levels present
    unsigned int maxLevel = 0;

    for (int i = 0; i < MaxResolutionLevels; i++)
    {
        std::filesystem::path path = tilePath / fmt::format("level{:d}", i);
        std::error_code ec;
        if (!std::filesystem::is_directory(path, ec))
            continue;

        maxLevel = i + baseSplit;
        int uLimit = 2 << maxLevel;
        int vLimit = 1 << maxLevel;

        for (const auto& d : std::filesystem::directory_iterator(path, ec))
        {
            if (!std::filesystem::is_regular_file(d, ec))
                continue;

            int u = -1;
            int v = -1;
            if (auto filename = celestia::util::PathToString(d.path().filename());
                filename.size() < tilePrefix.size()
                || std::string_view{filename.data(), tilePrefix.size()} != tilePrefix
                || std::sscanf(filename.c_str() + tilePrefix.size(), "%d_%d.", &u, &v) != 2
                || u < 0 || u >= uLimit
                || v < 0 || v >= vLimit)
                continue;

            // Found a tile, so add it to the quadtree
            addTileToTree(std::make_unique<Tile>(), maxLevel, (unsigned int) u, (unsigned int) v);
        }
    }

    nResolutionLevels = maxLevel + 1;
}


void
VirtualTexture::addTileToTree(std::unique_ptr<Tile> tile, unsigned int lod, unsigned int u, unsigned int v)
{
    TileQuadtreeNode* node = &tileTree[u >> lod];

    for (unsigned int i = 0; i < lod; i++)
    {
        unsigned int mask = 1 << (lod - i - 1);
        unsigned int child = (((v & mask) << 1) | (u & mask)) >> (lod - i - 1);
        if (!node->children[child])
            node->children[child] = std::make_unique<TileQuadtreeNode>();
        node = node->children[child].get();
    }

    // Verify that the tile doesn't already exist
    if (!node->tile)
        node->tile = std::move(tile);
}


std::unique_ptr<VirtualTexture>
LoadVirtualTexture(const std::filesystem::path& filename, Texture::Colorspace colorspace,
                   std::shared_ptr<celestia::engine::RemoteTextureCache> remoteCache,
                   bool remoteDescriptor)
{
    std::ifstream in(filename, std::ios::in);

    if (!in.good())
    {
        GetLogger()->error("Error opening virtual texture file: {}\n", filename);
        return nullptr;
    }

    return LoadVirtualTexture(in, filename.parent_path(), colorspace, std::move(remoteCache), remoteDescriptor);
}

bool
ValidateRemoteVirtualTexture(const std::filesystem::path& filename)
{
    std::ifstream in(filename);
    return LoadVirtualTexture(in, {}, Texture::DefaultColorspace, {}, true, true) != nullptr;
}
