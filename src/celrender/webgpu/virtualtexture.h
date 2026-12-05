// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>

#include <celengine/resourcesystem.h>
#include <celengine/virtualtexturelayout.h>

#include "texture.h"

namespace celestia::render::webgpu
{

class Context;

struct VirtualTextureNode
{
    std::array<std::uint32_t, 4> children{};
    std::array<float, 4> rectangle{};
    std::array<float, 4> atlas{};
    // Layer, tile width/height; node 0 uses the last component for configured anisotropy.
    std::array<std::uint32_t, 4> storage{};
};

class VirtualTexture final : public engine::ResourceCacheBase
{
public:
    static std::unique_ptr<VirtualTexture> create(
        Context&, engine::ResourceSystem&, const engine::VirtualTextureDescriptor&,
        const Texture2D::Options&, std::string& error, std::size_t byteBudget = 128 * 1024 * 1024);
    ~VirtualTexture() override;
    const Texture2D& texture() const;
    bool prepare(const std::array<float, 16>& clipFromModel, const std::array<float, 16>& viewFromModel,
                 const std::array<float, 4>& uvTransform, unsigned int width, unsigned int height,
                 std::string& error);
    bool prepareRegion(const std::array<float, 4>& bounds, unsigned int pixelWidth, unsigned int pixelHeight,
                       std::string& error);
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t graceFrames) override;
    std::size_t residentTiles() const;
    bool pending() const;
    const std::string& error() const;

private:
    struct Impl;
    explicit VirtualTexture(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
