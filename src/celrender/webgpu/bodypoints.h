// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <Eigen/Core>

#include "catalogstars.h"
#include "ellipsoid.h"
#include "starfield.h"
#include "legacystars.h"

class Body;
class Star;
class Color;

namespace celestia::render::webgpu
{

class BodyPoints
{
public:
    explicit BodyPoints(Context& context) : m_context(context), m_field(context), m_legacy(context) {}
    bool draw(const Observer&, const Body&, float irradiance, const CatalogStars::Options&,
              float distanceToScreen, const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
              const wgpu::RenderPassEncoder&, std::string& error);
    bool drawStar(const Observer&, const Star&, const CatalogStars::Options&, float distanceToScreen,
                  const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
                  const wgpu::RenderPassEncoder&, std::string& error);

private:
    bool drawPoint(const Observer&, const Eigen::Vector3f&, float radius, const Color&,
                   float irradiance, bool emissive, bool useHalos, const CatalogStars::Options&, float distanceToScreen,
                   const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
                   const wgpu::RenderPassEncoder&, std::string& error);
    Context& m_context;
    StarField m_field;
    LegacyStars m_legacy;
    ColorTemperatureTable m_colors{ ColorTableType::SunWhite };
    std::uint32_t m_samples{ 0 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
};

} // namespace celestia::render::webgpu
