// Copyright (C) 2001-present, Celestia Development Team
//
// Orbit sampling and rendering policy extracted from render.cpp.
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "orbitplot.h"

#include <algorithm>

#include "body.h"
#include "orbitsampler.h"
#include "rendercolors.h"

namespace celestia::engine
{

void
initializeOrbitPlot(CurvePlot& plot, const ephem::Orbit& orbit, double time)
{
    double startTime = time;
    if (orbit.isPeriodic())
        startTime = time - orbit.getPeriod();
    else
    {
        double begin = 0, end = 0;
        orbit.getValidRange(begin, end);
        if (begin != end)
            startTime = begin;
    }
    OrbitSampler sampler;
    orbit.sample(startTime, startTime + orbit.getPeriod(), sampler);
    sampler.insertForward(&plot);
}

void
updateOrbitPlot(CurvePlot& plot, const ephem::Orbit& orbit, double time, const OrbitPlotOptions& options)
{
    if (plot.empty() || !orbit.isPeriodic())
        return;
    // Periodic orbits still change under perturbations. Keep a moving window
    // with slack to avoid resampling the entire trajectory every frame.
    constexpr double WindowSlack = 0.2;
    double period = orbit.getPeriod();
    double endTime = time + period * options.windowEnd;
    double startTime = endTime - period * options.periodsShown;
    double currentWindowStart = plot.startTime();
    double currentWindowEnd = plot.endTime();
    double newWindowStart = startTime - period * WindowSlack;
    double newWindowEnd = endTime + period * WindowSlack;
    if (startTime < currentWindowStart)
    {
        plot.removeSamplesAfter(newWindowEnd);
        plot.removeSamplesBefore(plot.startTime() * (1.0 + 1.0e-15));
        OrbitSampler sampler;
        orbit.sample(newWindowStart, std::min(currentWindowStart, newWindowEnd), sampler);
        sampler.insertBackward(&plot);
    }
    else if (endTime > currentWindowEnd)
    {
        plot.removeSamplesBefore(newWindowStart);
        plot.removeSamplesAfter(plot.endTime() * (1.0 - 1.0e-15));
        OrbitSampler sampler;
        orbit.sample(std::max(currentWindowEnd, newWindowStart), newWindowEnd, sampler);
        sampler.insertForward(&plot);
    }
}

void
renderOrbitPlot(const CurvePlot& plot, const ephem::Orbit& orbit, double time, const OrbitPlotOptions& options,
                const Eigen::Affine3d& modelview, double nearZ, double farZ,
                const Eigen::Vector3d frustumNormals[], double subdivisionThreshold, const Eigen::Vector4f& color)
{
    if (plot.empty())
        return;
    if (orbit.isPeriodic())
    {
        double windowEnd = time + orbit.getPeriod() * options.windowEnd;
        double windowStart = windowEnd - orbit.getPeriod() * options.periodsShown;
        if (!options.fading || options.linearFadeFraction == 0)
            plot.render(modelview, nearZ, farZ, frustumNormals, subdivisionThreshold, windowStart, windowEnd, color);
        else
            plot.renderFaded(modelview, nearZ, farZ, frustumNormals, subdivisionThreshold, windowStart, windowEnd,
                             color, windowStart, windowStart + (windowEnd - windowStart) * options.linearFadeFraction);
    }
    else if (options.partialTrajectories)
        plot.render(modelview, nearZ, farZ, frustumNormals, subdivisionThreshold, plot.startTime(), time, color);
    else
        plot.render(modelview, nearZ, farZ, frustumNormals, subdivisionThreshold, color);
}

Eigen::Vector4f
orbitPlotColor(const Body* body, bool selected, float opacity, const RendererColors& colors)
{
    Color color;
    if (selected)
        color = colors.SelectionOrbit;
    else if (body == nullptr || !GetBodyFeaturesManager()->getOrbitColor(body, color))
    {
        auto classification = body == nullptr ? BodyClassification::Stellar : body->getOrbitClassification();
        switch (classification)
        {
        case BodyClassification::Moon: color = colors.MoonOrbit; break;
        case BodyClassification::MinorMoon: color = colors.MinorMoonOrbit; break;
        case BodyClassification::Asteroid: color = colors.AsteroidOrbit; break;
        case BodyClassification::Comet: color = colors.CometOrbit; break;
        case BodyClassification::Spacecraft: color = colors.SpacecraftOrbit; break;
        case BodyClassification::Stellar: color = colors.StarOrbit; break;
        case BodyClassification::DwarfPlanet: color = colors.DwarfPlanetOrbit; break;
        default: color = colors.PlanetOrbit; break;
        }
    }
    return Eigen::Vector4f(color.red(), color.green(), color.blue(), opacity * color.alpha());
}

} // namespace celestia::engine
