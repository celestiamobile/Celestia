// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>

#include <celengine/body.h>
#include <celengine/orbitplot.h>
#include <celengine/rendercolors.h>
#include <celengine/selection.h>

#include "ellipsoid.h"

class Observer;
class Star;
class Universe;

namespace celestia::render::webgpu
{

class OrbitRenderer
{
public:
    struct Options
    {
        bool enabled{ false };
        BodyClassification mask{ BodyClassification::Planet | BodyClassification::Moon | BodyClassification::Stellar };
        Selection selection;
        float minimumSize{ 20 };
        float width{ 1 };
        engine::OrbitPlotOptions plot;
        engine::RendererColors colors{ engine::RendererColors::defaults() };
    };

    explicit OrbitRenderer(Context&);
    ~OrbitRenderer();
    bool prepare(const Observer&, const Universe&, std::span<const Star* const>, const Options&,
                  const RenderTarget&, std::string& error);
    bool draw(const Observer&, const Options&, const RenderTarget&, EllipsoidRenderer::DepthInterval,
               const wgpu::RenderPassEncoder&, std::string& error);
    std::optional<float> nearestZ() const;
    std::optional<float> farthestZ() const;
    std::size_t count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
