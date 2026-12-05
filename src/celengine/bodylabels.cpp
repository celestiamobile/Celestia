// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "bodylabels.h"

#include <algorithm>

#include <Eigen/Geometry>

#include <celephem/orbit.h>
#include <celmath/intersect.h>
#include "frame.h"
#include "frametree.h"
#include "renderlistentry.h"
#include "timeline.h"
#include "timelinephase.h"
#include "location.h"

namespace celestia::engine
{

std::vector<LocationLabel>
buildLocationLabels(const Body& body, const Eigen::Vector3d& position,
                     const Eigen::Quaterniond& orientation, const LocationLabelOptions& options)
{
    auto* features = GetBodyFeaturesManager();
    if (!features->hasLocations(&body))
        return {};
    std::vector<LocationLabel> labels;
    Eigen::Vector3f axes = body.getSemiAxes();
    double radius = axes.maxCoeff();
    Eigen::Vector3d origin = orientation * -position;
    Eigen::Vector3d viewNormal = (options.cameraOrientation.conjugate() * -Eigen::Vector3f::UnitZ()).cast<double>();
    math::Ellipsoidd ellipsoid(axes.cast<double>());
    Eigen::Matrix3d matrix = orientation.conjugate().toRotationMatrix();
    float minimumSize = options.minimumFeatureSize * options.screenDpi / 96.0f;
    auto locations = features->getLocations(&body);
    for (const auto* location : *locations)
    {
        auto type = location->getFeatureType();
        if ((type & options.filter) == 0)
            continue;
        Eigen::Vector3d local = location->getPosition().cast<double>();
        Eigen::Vector3d surface = local * 1.0001;
        Eigen::Vector3d labelPosition = position + matrix * local;
        float size = location->getImportance() < 0 ? location->getSize() : location->getImportance();
        if (size / static_cast<float>(labelPosition.norm() * options.pixelSize) <= minimumSize ||
            labelPosition.dot(viewNormal) <= 0)
            continue;
        if (!body.isEllipsoid() && local.norm() < radius)
            surface = local * (radius * 1.01 / local.norm());
        double intersection = 0;
        Eigen::ParametrizedLine<double, 3> ray(origin, surface - origin);
        if (math::testIntersection(ray, ellipsoid, intersection) && intersection < 1)
            continue;
        double plane = std::max(viewNormal.dot(position) - radius, -options.nearDistance * 1.001);
        labelPosition *= plane / viewNormal.dot(labelPosition);
        std::optional<MarkerSymbol> marker;
        float markerSize = 8;
        if (type & Location::City)
        {
            marker = MarkerSymbol::X;
            markerSize = 3;
        }
        else if (type & (Location::LandingSite | Location::Observatory))
            marker = MarkerSymbol::Plus;
        else if (type & (Location::Crater | Location::Patera))
            marker = MarkerSymbol::Circle;
        else if (type & (Location::Mons | Location::Tholus))
            marker = MarkerSymbol::Triangle;
        else if (type & Location::EruptiveCenter)
            marker = MarkerSymbol::Square;
        Color color = location->isLabelColorOverridden() ? location->getLabelColor() : options.color;
        labels.push_back({ { labelPosition.cast<float>(), location->getName(true), color }, marker, markerSize });
    }
    return labels;
}

BodyClassification
translateLabelModeToClassMask(RenderLabels mode)
{
    BodyClassification mask = BodyClassification::EmptyMask;
    if (util::is_set(mode, RenderLabels::PlanetLabels))
        mask |= BodyClassification::Planet;
    if (util::is_set(mode, RenderLabels::DwarfPlanetLabels))
        mask |= BodyClassification::DwarfPlanet;
    if (util::is_set(mode, RenderLabels::MoonLabels))
        mask |= BodyClassification::Moon;
    if (util::is_set(mode, RenderLabels::MinorMoonLabels))
        mask |= BodyClassification::MinorMoon;
    if (util::is_set(mode, RenderLabels::AsteroidLabels))
        mask |= BodyClassification::Asteroid;
    if (util::is_set(mode, RenderLabels::CometLabels))
        mask |= BodyClassification::Comet;
    if (util::is_set(mode, RenderLabels::SpacecraftLabels))
        mask |= BodyClassification::Spacecraft;
    return mask;
}

namespace
{
Color bodyLabelColor(BodyClassification classification, const RendererColors& colors)
{
    switch (classification)
    {
    case BodyClassification::Planet: return colors.PlanetLabel;
    case BodyClassification::DwarfPlanet: return colors.DwarfPlanetLabel;
    case BodyClassification::Moon: return colors.MoonLabel;
    case BodyClassification::MinorMoon: return colors.MinorMoonLabel;
    case BodyClassification::Asteroid: return colors.AsteroidLabel;
    case BodyClassification::Comet: return colors.CometLabel;
    case BodyClassification::Spacecraft: return colors.SpacecraftLabel;
    default: return Color::Black;
    }
}
}

std::vector<BodyLabel>
buildBodyLabels(std::span<const RenderListEntry> entries, const math::InfiniteFrustum& frustum,
                double time, float pixelSize, float minimumSize, RenderLabels mode,
                const RendererColors& colors)
{
    std::vector<BodyLabel> labels;
    auto classMask = translateLabelModeToClassMask(mode);
    const Body* lastPrimary = nullptr;
    math::Sphered primarySphere;
    for (const auto& entry : entries)
    {
        if (entry.renderableType != RenderListEntry::RenderableBody ||
            !util::is_set(entry.body->getOrbitClassification(), classMask) ||
            frustum.testSphere(entry.position, entry.radius) == math::FrustumAspect::Outside)
            continue;
        const auto* body = entry.body;
        float size = static_cast<float>(body->getOrbit(time)->getBoundingRadius() / entry.distance) / pixelSize;
        if (size <= minimumSize || body->getName().empty())
            continue;
        const auto& phase = body->getTimeline()->findPhase(time);
        const auto* primary = phase.getFrameTree()->getOwner().body();
        Eigen::Vector3f position = entry.position *
            (1.0f - body->getBoundingRadius() * 1.01f / entry.position.norm());
        if (primary != nullptr && primary->isEllipsoid())
        {
            if (primary != lastPrimary)
            {
                Eigen::Vector3d offset = phase.orbitFrame()->getOrientation(time).conjugate() *
                                        phase.orbit()->positionAtTime(time);
                primarySphere = math::Sphered(entry.position.cast<double>() - offset, primary->getRadius());
                lastPrimary = primary;
            }
            Eigen::ParametrizedLine<double, 3> ray(Eigen::Vector3d::Zero(), position.cast<double>());
            double intersection = 0;
            bool behind = math::testIntersection(ray, primarySphere, intersection) && intersection < 1;
            if (!behind)
            {
                // Pull labels of low-orbiting objects in front of their primary's tangent plane.
                double distance = primarySphere.center.norm();
                double tangent = 1.0 - primarySphere.radius / distance;
                double plane = primarySphere.center.dot(primarySphere.center * tangent);
                float fraction = static_cast<float>(plane / primarySphere.center.dot(position.cast<double>()));
                if (fraction < 1 && fraction > 0)
                    position *= fraction;
            }
        }
        Color color = bodyLabelColor(body->getOrbitClassification(), colors);
        color.alpha(std::min(1.0f, (size - minimumSize) / minimumSize) * color.alpha());
        labels.push_back({ position, body->getName(true), color });
    }
    return labels;
}

} // namespace celestia::engine
