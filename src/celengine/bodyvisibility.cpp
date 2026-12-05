// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "bodyvisibility.h"

#include <celutil/flag.h>
#include "solarsys.h"

namespace celestia::engine
{

BodyClassification bodyVisibilityMask(RenderFlags renderFlags)
{
    // Invisible reference points may still have visible labels.
    BodyClassification flags = BodyClassification::Invisible;
    if (util::is_set(renderFlags, RenderFlags::ShowPlanets))
        flags |= BodyClassification::Planet;
    if (util::is_set(renderFlags, RenderFlags::ShowDwarfPlanets))
        flags |= BodyClassification::DwarfPlanet;
    if (util::is_set(renderFlags, RenderFlags::ShowMoons))
        flags |= BodyClassification::Moon;
    if (util::is_set(renderFlags, RenderFlags::ShowMinorMoons))
        flags |= BodyClassification::MinorMoon;
    if (util::is_set(renderFlags, RenderFlags::ShowAsteroids))
        flags |= BodyClassification::Asteroid;
    if (util::is_set(renderFlags, RenderFlags::ShowComets))
        flags |= BodyClassification::Comet;
    if (util::is_set(renderFlags, RenderFlags::ShowSpacecrafts))
        flags |= BodyClassification::Spacecraft;
    return flags;
}

bool isBodyVisible(const Body* body, BodyClassification mask)
{
    auto classification = body->getClassification();
    switch (classification)
    {
    case BodyClassification::Diffuse:
        return body->isVisible();
    case BodyClassification::Component:
    case BodyClassification::SurfaceFeature:
        for (const PlanetarySystem* system = body->getSystem(); system != nullptr;)
        {
            const auto* primary = system->getPrimaryBody();
            if (primary == nullptr)
                return false;
            auto primaryClass = primary->getClassification();
            if (!util::is_set(primaryClass, BodyClassification::SurfaceFeature | BodyClassification::Component))
                return primary->isVisible() && util::is_set(primaryClass, mask);
            system = primary->getSystem();
        }
        [[fallthrough]];
    default:
        return body->isVisible() && util::is_set(classification, mask);
    }
}

} // namespace celestia::engine
