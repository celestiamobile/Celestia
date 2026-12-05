// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <cstddef>
#include <array>
#include <memory>
#include <string>

#include <celutil/texhandle.h>

namespace celestia::engine
{
class TexturePaths;
class ResourceSystem;
enum class TextureResolution : int;
}

namespace celestia::render::webgpu
{

class Context;
class Texture2D;

class TextureCache
{
public:
    // A supplied coordinator remains caller-driven and shares its worker pool and upload budget.
    explicit TextureCache(Context&, std::shared_ptr<engine::ResourceSystem> = {});
    ~TextureCache();
    TextureCache(const TextureCache&) = delete;
    TextureCache& operator=(const TextureCache&) = delete;

    // Asynchronous requests return a marked pending placeholder, never a placeholder on failure.
    const Texture2D* find(const engine::TexturePaths&, util::TextureHandle, bool clampV,
                          std::string& error, bool clampU = false);
    void setResolution(engine::TextureResolution);
    void setAnisotropy(unsigned int);
    engine::TextureResolution resolution() const;
    void beginFrame();
    void setAsynchronous(bool);
    void setUploadBudgetBytes(std::size_t);
    void setVirtualTextureBudgetBytes(std::size_t);
    void purgeStale(std::uint64_t graceFrames);
    bool prepare(const Texture2D&, const std::array<float, 16>& clipFromModel,
                 const std::array<float, 16>& viewFromModel, const std::array<float, 4>& uvTransform,
                 unsigned int width, unsigned int height, std::string& error);
    bool prepareRegion(const Texture2D&, const std::array<float, 4>& bounds,
                       unsigned int pixelWidth, unsigned int pixelHeight, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
