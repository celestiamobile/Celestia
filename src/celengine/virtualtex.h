// virtualtex.h
//
// Copyright (C) 2003, Chris Laurel
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <celengine/resourcesystem.h>
#include <celengine/texture.h>
#include <celimage/image.h>

namespace celestia::engine
{
class TerrainTiles;
class SurfaceRegions;
enum class RegionMap;
}

enum class TileLayout { Ordinary, Material, Survey };

class VirtualTexture : public Texture, public celestia::engine::ResourceCacheBase
{
public:
    VirtualTexture(const std::filesystem::path& _tilePath,
                   unsigned int _baseSplit,
                   unsigned int _tileSize,
                   const std::string& _tilePrefix,
                   const std::string& _tileType,
                   Colorspace _colorspace, TileLayout = TileLayout::Ordinary);
    ~VirtualTexture() override;
    const celestia::engine::SurfaceRegions* regions() const { return regionalMaterial.get(); }

    // Called on the render thread by TextureTraits::upload once the VT is in
    // the texture cache. Registers it so it gets per-frame ticks.
    void attachToResourceSystem(celestia::engine::ResourceSystem& system);

    TextureTile getTile(int lod, int u, int v) override;
    void bind(celestia::gpu::TextureSlot = {}) override;

    int getLODCount() const override;
    int getUTileCount(int lod) const override;
    int getVTileCount(int lod) const override;
    void beginUsage() override;
    void endUsage() override;

    // ResourceCacheBase — render thread only.
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t graceFrames) override;

private:
    friend class celestia::engine::TerrainTiles;
    friend class celestia::engine::SurfaceRegions;
    VirtualTexture(unsigned int split, unsigned int side) :
        Texture(side << (split + 1), side << split),
        baseSplit(split), nResolutionLevels(split + 1), colorspace(LinearColorspace) {}
    std::filesystem::path tileFile(unsigned int diskLod, unsigned int u, unsigned int v) const;

    enum class TileState : std::uint8_t
    {
        NotLoaded,
        Loading,
        Loaded,
        Failed,
    };

    struct Tile
    {
        Tile() = default;
        TileState                     state{ TileState::NotLoaded };
        std::uint32_t                 requiredBytes{ 0 };
        std::uint64_t                 lastUsedFrame{ 0 };
        std::unique_ptr<ImageTexture> tex{ nullptr };
    };

    struct TileQuadtreeNode
    {
        TileQuadtreeNode() = default;
        std::unique_ptr<Tile> tile{ nullptr };
        std::array<std::unique_ptr<TileQuadtreeNode>, 4> children{ nullptr, nullptr, nullptr, nullptr };
    };

    // Decoded payload posted worker -> render. drainReady() turns the Image
    // into an ImageTexture on the render thread.
    struct ReadyTile
    {
        unsigned int                                  lod{ 0 };
        unsigned int                                  u{ 0 };
        unsigned int                                  v{ 0 };
        std::unique_ptr<celestia::engine::Image>      image;
        std::uint32_t                                 retryBytes{ 0 };
    };

    // Shared cross-thread queue, captured by worker lambdas via shared_ptr so
    // an in-flight load can outlive the VirtualTexture.
    struct SharedQueue
    {
        std::mutex             mutex;
        std::deque<ReadyTile>  ready;
        std::size_t            bytes{ 0 };
        std::size_t            pendingBytes{ 0 };
    };

    void populateTileTree(TileLayout);
    void addTileToTree(std::unique_ptr<Tile> tile, unsigned int lod, unsigned int u, unsigned int v);
    void requestTile(Tile* tile, unsigned int lod, unsigned int u, unsigned int v);
    Tile* findTile(unsigned int lod, unsigned int u, unsigned int v) const noexcept;
    static bool purgeTreeRecursive(TileQuadtreeNode& node,
                                   std::uint64_t now,
                                   std::uint64_t graceFrames);

private:
    std::filesystem::path tilePath;
    std::filesystem::path tileExt;
    std::string tilePrefix;
    unsigned int baseSplit{ 0 };
    unsigned int ticks{ 0 };
    unsigned int tilesRequested{ 0 };
    unsigned int nResolutionLevels{ 0 };
    Colorspace colorspace;
    std::shared_ptr<const celestia::engine::SurfaceRegions> regionalMaterial;
    std::optional<celestia::engine::RegionMap> channel;
    bool landMaskInAlpha{};

    celestia::engine::ResourceSystem* m_system{ nullptr };
    std::shared_ptr<SharedQueue>      m_queue{ std::make_shared<SharedQueue>() };

    std::array<TileQuadtreeNode, 2> tileTree{};
};

struct VirtualTextureInfo
{
    std::filesystem::path directory;
    unsigned int baseSplit, tileSize;
    std::string tilePrefix, tileType;
    bool hasRoot() const;
};

std::unique_ptr<VirtualTextureInfo> LoadVirtualTextureInfo(const std::filesystem::path& filename);
std::unique_ptr<VirtualTexture>
LoadVirtualTexture(const std::filesystem::path& filename, Texture::Colorspace colorspace, TileLayout = TileLayout::Ordinary);
