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
#include <vector>
#include <celengine/referencemarkgeometry.h>
#include <celengine/renderlistentry.h>
#include "ellipsoid.h"

namespace celestia::render::webgpu
{

class ReferenceMarks
{
public:
    explicit ReferenceMarks(Context&);
    ~ReferenceMarks();
    bool prepare(const Observer&, std::span<const Body* const>, const engine::RendererColors&, int screenDpi,
                  const RenderTarget&, std::vector<RenderListEntry>&, std::string& error);
    bool draw(const RenderListEntry&, const Observer&, const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
               const wgpu::RenderPassEncoder&, std::string& error);
    std::span<const engine::BodyLabel> labels() const;
    std::size_t count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
