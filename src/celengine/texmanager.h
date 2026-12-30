// texmanager.h
//
// Copyright (C) 2001-present, Celestia Development Team
// Copyright (C) 2001 Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include <celutil/classops.h>
#include <celutil/flag.h>
#include <celutil/fsutils.h>
#include <celutil/texhandle.h>
#include "gltftexture.h"
#include "texture.h"

namespace celestia::engine
{

enum class TextureResolution : int
{
    lores = 0,
    medres,
    hires,
};

enum class TextureFlags : unsigned int
{
    None             = 0,
    WrapTexture      = 0x1,
    NoMipMaps        = 0x2,
    BorderClamp      = 0x4,
    LinearColorspace = 0x8,
    HeightMap        = 0x10,
    Mesh             = 0x20,
};

ENUM_CLASS_BITWISE_OPS(TextureFlags)

using EncodedImage = std::shared_ptr<const std::vector<unsigned char>>;
struct SurfaceRegion;

struct TextureInfo
{
    std::filesystem::path path;
    TextureFlags flags;
    float bumpHeight{ 0.0f };
    EncodedImage encoded;
    GltfTextureOptions gltf;
    std::shared_ptr<const SurfaceRegion> regions;
    std::optional<bool> linearRendering;
    const gpu::Device* device{ nullptr };
};

class TexturePaths : private util::NoCopy
{
public:
    // Thread-safe: getHandle/getInfo/samePath may be called from any thread.
    // Geometry decode runs on a worker and calls getHandle(); the texture
    // cache reads back via getInfo()/samePath() on the render thread.
    util::TextureHandle getHandle(const std::filesystem::path& filename,
                                  const std::filesystem::path& directory,
                                  TextureFlags flags = TextureFlags::None,
                                  float bumpHeight = 0.0f);
    bool getInfo(util::TextureHandle, TextureResolution, TextureInfo&) const;
    util::TextureHandle registerRegions(std::shared_ptr<const SurfaceRegion>, util::TextureHandle base);
    util::TextureHandle meshHandle(util::TextureHandle) const;
    util::TextureHandle getModelTexture(const std::filesystem::path&, TextureFlags, GltfTextureOptions, EncodedImage&);
    bool samePath(util::TextureHandle, TextureResolution, TextureResolution) const;

private:
    static constexpr inline auto ResolutionCount = 3U;

    enum class PathIndex : std::uint32_t { Invalid = ~UINT32_C(0) };
    enum class PathSetIndex : std::uint32_t { Invalid = ~UINT32_C(0) };

    using PathSet = std::array<PathIndex, ResolutionCount>;

    struct Info
    {
        Info(PathSetIndex, TextureFlags, float);

        PathSetIndex pathSet;
        TextureFlags flags;
        float bumpHeight;
    };

    struct InfoHash
    {
        std::size_t operator()(const Info&) const;
    };

    struct InfoEqual
    {
        bool operator()(const Info&, const Info&) const;
    };

    using DirectoryPaths = std::unordered_map<std::filesystem::path, PathSetIndex, util::PathHasher>;

    PathSetIndex getPathSetIndex(const std::filesystem::path&, const std::filesystem::path&);
    util::TextureHandle registerTexture(const Info&) const;
    bool checkPath(const std::filesystem::path&, const std::filesystem::path&, PathSetIndex&);

    std::vector<std::filesystem::path> m_paths;
    std::vector<PathSet> m_pathSets;
    std::map<std::pair<std::filesystem::path, GltfTextureOptions>, PathSetIndex> m_modelImages;
    std::unordered_map<PathSetIndex, GltfTextureOptions> m_gltfOptions;
    std::unordered_map<std::filesystem::path, std::weak_ptr<const std::vector<unsigned char>>, util::PathHasher> m_encoded;
    mutable std::vector<Info> m_info;
    std::unordered_map<util::TextureHandle, std::shared_ptr<const SurfaceRegion>> m_regions;

    std::unordered_map<std::filesystem::path, DirectoryPaths, util::PathHasher> m_dirPaths;
    mutable std::unordered_map<Info, util::TextureHandle, InfoHash, InfoEqual> m_handles;

    // Guards all member containers (see class comment for the threading
    // contract).
    mutable std::mutex m_mutex;
};

class TextureTraits;
template <typename Traits> class AsyncResourceCache;
class ResourceSystem;

class TextureManager
{
public:
    TextureManager(std::shared_ptr<const TexturePaths>, TextureResolution, ResourceSystem&);
    ~TextureManager();

    Texture* find(util::TextureHandle handle);
    util::TextureHandle meshHandle(util::TextureHandle handle) const { return m_paths->meshHandle(handle); }
    bool isLoading(util::TextureHandle handle) const;
    bool mayHaveAlpha(util::TextureHandle handle);
    Texture* findShadow(util::TextureHandle handle);
    TextureResolution resolution() const noexcept { return m_resolution; }
    void resolution(TextureResolution);

private:
    std::shared_ptr<const TexturePaths> m_paths;
    TextureResolution m_resolution;
    ResourceSystem& m_system;
    std::unique_ptr<AsyncResourceCache<TextureTraits>> m_cache;
    std::unique_ptr<AsyncResourceCache<TextureTraits>> m_shadowCache;
};

} // end namespace celestia::engine
