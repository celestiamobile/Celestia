// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxyphotometry.h"

#include <iterator>

#include "galaxy.h"

namespace celestia::engine
{

Eigen::Vector3f
GalaxyPhotometry::light(const Eigen::Vector3f& direction) const
{
    return interpolateGalaxyLight(direction, [&](int x, int y) {
        return Eigen::Map<const Eigen::Vector3f>(samples[y * GalaxyAzimuthSamples + x]);
    });
}

const GalaxyPhotometry*
GalaxyPhotometry::find(GalaxyType type, const GalaxyProfile& profile)
{
    if (type < GalaxyType::S0 || type >= GalaxyType::E0 ||
        profile != GalaxyProfile{ .branchedArms = profile.branchedArms })
        return nullptr;

    static constexpr GalaxyPhotometry tables[] = {
#include "galaxyphotometry.inc"
    };
    constexpr int spiralTypes = static_cast<int>(GalaxyType::E0) - static_cast<int>(GalaxyType::Sa);
    static_assert(std::size(tables) == 1 + 2 * spiralTypes);
    // S0 has a single profile, followed by both arm patterns for each spiral.
    if (type == GalaxyType::S0)
        return &tables[0];
    return &tables[1 + 2 * (static_cast<int>(type) - static_cast<int>(GalaxyType::Sa)) + profile.branchedArms];
}

} // namespace celestia::engine
