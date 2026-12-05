// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <string>

#include "ellipsoid.h"

namespace celestia::render::webgpu
{

class RingRenderer
{
public:
    enum class Half { All, Far, Near };

    RingRenderer(Context&, std::shared_ptr<TextureCache>);
    ~RingRenderer();
    RingRenderer(const RingRenderer&) = delete;
    RingRenderer& operator=(const RingRenderer&) = delete;

    bool draw(const Observer&, const Body&, const engine::TexturePaths&, const RenderTarget&,
              const EllipsoidRenderer::DepthInterval&, const wgpu::RenderPassEncoder&,
              Half, float splitRadiusKm, std::string& error, const ScatteringParameters* = nullptr,
              const EclipseShadows* = nullptr, bool ringShadows = true, const BodyLighting* = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
