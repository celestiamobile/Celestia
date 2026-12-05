// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <span>
#include <string>

#include "ellipsoid.h"

class Body;
class Observer;
class Star;

namespace celestia::render::webgpu
{

class CometRenderer
{
public:
    explicit CometRenderer(Context&);
    ~CometRenderer();
    bool draw(const Observer&, const Body&, std::span<const Star* const>, float tailLength,
              float discSizeInPixels, const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
              const wgpu::RenderPassEncoder&, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
