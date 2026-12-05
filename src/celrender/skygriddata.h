// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <string>
#include <vector>

#include <Eigen/Geometry>

#include <celengine/labelalignment.h>
#include <celengine/renderflags.h>
#include <celengine/skygrid.h>

class Observer;
namespace celestia::engine { struct RendererColors; }

namespace celestia::render
{

struct SkyGridLabel
{
    std::string text;
    Eigen::Vector3f position;
    engine::LabelHorizontalAlignment horizontal;
    engine::LabelVerticalAlignment vertical;
    Color color{ Color::White };
};

struct SkyGridGeometry
{
    static constexpr int ArcSubdivisions = 100;
    std::vector<Eigen::Vector3f> arcs;
    std::array<Eigen::Vector3f, 8> crosses;
    std::vector<SkyGridLabel> labels;
    Eigen::Quaternionf worldFromGrid;
};

SkyGridGeometry buildSkyGridGeometry(double verticalFov, double aspect,
                                     const Eigen::Quaterniond& cameraOrientation,
                                     const engine::SkyGrid&);
std::array<Eigen::Vector3f, 200> buildEclipticLine();
std::vector<engine::SkyGrid> buildSkyGrids(const Observer&, RenderFlags, const engine::RendererColors&);

} // namespace celestia::render
