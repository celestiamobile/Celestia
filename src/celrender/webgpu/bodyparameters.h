// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <string>
#include <span>

#include <Eigen/Core>

#include <celengine/univcoord.h>

#include "ellipsoid.h"
#include "mesh.h"

class Body;
class Observer;
class Star;
class ColorTemperatureTable;
struct Surface;

namespace celestia::render::webgpu
{

struct ScatteringSettings
{
    unsigned int segments{ 3 };
    float extinctionThreshold{ 0.000125f };
    bool separateScaleHeights{ false };
};

struct BodyLighting
{
    std::array<AdditionalLight, 8> lights;
    unsigned int count{ 0 };
    float ambientLight{ 0 };
};

struct BodyPosition
{
    const Body* body;
    UniversalCoord position;
    bool illuminatesView{ true };
};

BodyLighting bodyLighting(const Observer&, const Body&, std::span<const Star* const>,
                          std::span<const BodyPosition>, const ColorTemperatureTable&,
                          float tintSaturation, bool planetshine, bool eclipses, bool linearRendering = true);
bool bodyParameters(const Observer&, const Body&, bool normalizedGeometry,
                     const EllipsoidRenderer::DepthInterval&, float aspectRatio,
                     LitMeshPipeline::Parameters&, std::string& error, const BodyLighting* = nullptr);
bool objectParameters(const Observer&, const Eigen::Vector3d& relativeKm, double radiusKm,
                       const Eigen::Matrix3f& rotation, const Eigen::Vector3f& scale,
                       const EllipsoidRenderer::DepthInterval&, float aspectRatio,
                       LitMeshPipeline::Parameters&, std::string& error);
void eclipseParameters(const Observer&, const Body&, std::span<const Body* const>,
                       EclipseShadows&);
bool ringShadowParameters(const Observer&, const Body&, const engine::TexturePaths&, TextureCache&,
                          const RenderTarget&, const EllipsoidRenderer::DepthInterval&,
                          LitMeshPipeline::Parameters&, LitMeshPipeline::Maps&, std::string& error);
bool atmosphereParameters(const Body&, const LitMeshPipeline::Parameters&, const ScatteringSettings&,
                          ScatteringParameters&, std::string& error);
float atmosphereShellHeight(const Body&, const ScatteringSettings&);
const ::Surface& bodySurface(const Observer&, const Body&);

} // namespace celestia::render::webgpu
