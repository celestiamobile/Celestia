// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <Eigen/Geometry>

class Body;
class CurvePlot;
namespace celestia::ephem { class Orbit; }

namespace celestia::engine
{

struct RendererColors;

struct OrbitPlotOptions
{
    double windowEnd{ 0.5 };
    double periodsShown{ 1.0 };
    double linearFadeFraction{ 0.0 };
    bool fading{ false };
    bool partialTrajectories{ false };
};

void initializeOrbitPlot(CurvePlot&, const ephem::Orbit&, double time);
void updateOrbitPlot(CurvePlot&, const ephem::Orbit&, double time, const OrbitPlotOptions&);
void renderOrbitPlot(const CurvePlot&, const ephem::Orbit&, double time, const OrbitPlotOptions&,
                     const Eigen::Affine3d& modelview, double nearZ, double farZ,
                     const Eigen::Vector3d frustumNormals[], double subdivisionThreshold,
                     const Eigen::Vector4f& color);
Eigen::Vector4f orbitPlotColor(const Body*, bool selected, float opacity, const RendererColors&);

} // namespace celestia::engine
