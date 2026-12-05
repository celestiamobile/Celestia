// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <string>

#include <webgpu/webgpu_cpp.h>

class Observer;
class Body;
class Star;
namespace celestia::engine { class TexturePaths; }

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;
class TextureCache;
struct ScatteringParameters;
struct EclipseShadows;
struct BodyLighting;

class EllipsoidRenderer
{
public:
    struct DepthInterval
    {
        double nearPlaneKm;
        double farPlaneKm;
    };

    explicit EllipsoidRenderer(Context&);
    EllipsoidRenderer(Context&, std::shared_ptr<TextureCache>);
    ~EllipsoidRenderer();
    EllipsoidRenderer(const EllipsoidRenderer&) = delete;
    EllipsoidRenderer& operator=(const EllipsoidRenderer&) = delete;

    bool render(const Observer&, const Body&, const engine::TexturePaths&, RenderTarget&,
                std::string& error);
    bool draw(const Observer&, const Body&, const engine::TexturePaths&, const RenderTarget&,
              const DepthInterval&, const wgpu::RenderPassEncoder&, std::string& error,
              bool cloudShadows = true, const EclipseShadows* = nullptr, bool ringShadows = true,
              const BodyLighting* = nullptr, bool nightMaps = true);
    bool drawClouds(const Observer&, const Body&, const engine::TexturePaths&, const RenderTarget&,
                    const DepthInterval&, const wgpu::RenderPassEncoder&, std::string& error,
                    const ScatteringParameters* = nullptr, const EclipseShadows* = nullptr,
                    bool ringShadows = true, const BodyLighting* = nullptr);
    bool drawStar(const Observer&, const Star&, const engine::TexturePaths&, const RenderTarget&,
                  const DepthInterval&, const wgpu::RenderPassEncoder&, std::string& error);
    bool drawLegacyAtmosphere(const Observer&, const Body&, const engine::TexturePaths&, const RenderTarget&,
                              const DepthInterval&, const wgpu::RenderPassEncoder&, std::string& error,
                              const BodyLighting* = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
