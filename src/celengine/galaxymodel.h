// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <compare>
#include <filesystem>
#include <memory>

class Galaxy;

namespace celestia::util
{
class AssociativeArray;
}

namespace celestia::engine
{

struct GalaxyProfile
{
    // Lengths in catalog radii; negative values inherit the type's profile.
    float diskScale{ -1 };
    float bulgeRadius{ -1 };
    float bulgeFraction{ -1 };
    float dustMultiplier{ 1 };
    bool branchedArms{ false };
    unsigned int irregularPattern{ 0 };
    auto operator<=>(const GalaxyProfile&) const = default;
};

struct GalaxyModel
{
    static constexpr float EllipticalExtent = 3.125f;
    static constexpr float DiskExtent = 1.25f;

    GalaxyProfile profile;
    float patternPhase{ 0 };
    double luminosityScale{ 1 };
};

std::unique_ptr<GalaxyModel> loadGalaxyModel(const Galaxy&, const util::AssociativeArray&,
                                             const std::filesystem::path&, bool modify);

} // namespace celestia::engine
