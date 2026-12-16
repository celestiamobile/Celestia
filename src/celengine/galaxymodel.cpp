// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxymodel.h"

#include <bit>
#include <cstdint>
#include <fstream>
#include <numbers>
#include <string_view>

#include <celastro/astro.h>
#include <celutil/associativearray.h>
#include <celutil/logger.h>
#include <celutil/parser.h>
#include <celutil/tokenizer.h>
#include "galaxy.h"

namespace celestia::engine
{
namespace
{

bool
applyModel(GalaxyModel& result, const Galaxy& galaxy, const std::filesystem::path& path)
{
    std::ifstream in(path);
    util::Tokenizer tokenizer(in);
    util::Parser parser(&tokenizer);
    if (!in || tokenizer.nextToken() != util::TokenType::Name || tokenizer.getNameValue() != "GalaxyModel")
    {
        util::GetLogger()->warn("Cannot read galaxy model {}.\n", path);
        return false;
    }
    const auto value = parser.readValue();
    const auto* model = value.getHash();
    if (!model || model->getNumber<double>("Version") != 1 || tokenizer.nextToken() != util::TokenType::End)
    {
        util::GetLogger()->warn("Invalid or unsupported galaxy model {}.\n", path);
        return false;
    }
    bool valid = true;
    auto invalid = [&](std::string_view key)
    {
        util::GetLogger()->warn("Ignoring invalid {} in {}.\n", key, path);
        valid = false;
    };
    auto boundaryMagnitude = model->getBoolean("BoundaryMagnitude");
    if (!boundaryMagnitude && model->getValue("BoundaryMagnitude"))
        invalid("BoundaryMagnitude");
    result.patternPhase = 0;
    // deepsky.pl inferred some absolute magnitudes from the distance to
    // the near edge. Recover the same observed flux at the center distance.
    if (boundaryMagnitude.value_or(false))
    {
        double distance = galaxy.getPosition().norm();
        if (distance > galaxy.getRadius())
        {
            double ratio = distance / (distance - galaxy.getRadius());
            result.luminosityScale = ratio * ratio;
        }
        else
            util::GetLogger()->warn("Ignoring BoundaryMagnitude for a host galaxy in {}.\n", path);
    }
    auto& profile = result.profile;
    if (galaxy.getGalaxyType() != GalaxyType::S0 && model->getValue("BranchedArms"))
    {
        if (auto branched = model->getBoolean("BranchedArms"))
            profile.branchedArms = *branched;
        else
            invalid("BranchedArms");
    }
    auto readLength = [&](std::string_view key, float minimum, float& target)
    {
        if (!model->getValue(key))
            return;
        float length = model->getLength<float>(key, astro::KM_PER_PARSEC<double>).value_or(0);
        float ratio = length / astro::lightYearsToParsecs(galaxy.getRadius());
        if (ratio >= minimum && ratio <= 1.f)
            target = ratio;
        else
            invalid(key);
    };
    // The disk is rasterized; the bulge is analytic and can be much smaller.
    readLength("DiskScaleLength", .04f, profile.diskScale);
    readLength("BulgeEffectiveRadius", .001f, profile.bulgeRadius);
    if (model->getValue("BulgeFraction"))
    {
        float fraction = model->getNumber<float>("BulgeFraction").value_or(-1);
        if (fraction >= 0 && fraction <= 1)
            profile.bulgeFraction = fraction;
        else
            invalid("BulgeFraction");
    }
    if (model->getValue("DustMultiplier"))
    {
        float multiplier = model->getNumber<float>("DustMultiplier").value_or(-1);
        if (multiplier >= 0 && multiplier <= 10)
            profile.dustMultiplier = multiplier;
        else
            invalid("DustMultiplier");
    }
    return valid;
}

} // namespace

std::unique_ptr<GalaxyModel>
loadGalaxyModel(const Galaxy& galaxy, const util::AssociativeArray& params, const std::filesystem::path& resPath,
                bool modify)
{
    bool hasModel = params.getValue("GalaxyModel") != nullptr;
    auto result = std::make_unique<GalaxyModel>();
    auto type = galaxy.getGalaxyType();
    // Stable across catalog reordering.
    std::uint32_t seed = 2166136261u;
    Eigen::Vector3f position = galaxy.getPosition().cast<float>();
    for (int i = 0; i < 3; ++i)
        seed = (seed ^ std::bit_cast<std::uint32_t>(position[i])) * 16777619u;
    if (type == GalaxyType::Irr || type >= GalaxyType::E0)
    {
        if (type == GalaxyType::Irr)
        {
            result->profile.irregularPattern = (seed >> 16) % 4;
            // Preserve the triaxial catalog axes when varying the pattern.
            result->patternPhase = (seed & 1) ? std::numbers::pi_v<float> : 0.f;
        }
        if (hasModel)
        {
            util::GetLogger()->warn("GalaxyModel v1 only supports disk galaxies.\n");
            if (modify)
                return nullptr;
        }
        return result;
    }

    // Rotate the shared disk, not its normal.
    result->patternPhase = (seed >> 8) * (2 * std::numbers::pi_v<float> / 16777216.f);
    // Hart et al. (2016): roughly 64% two-armed. Share one alternate
    // pattern for the remaining spirals rather than caching a disk per object.
    result->profile.branchedArms = type != GalaxyType::S0 && (seed % 100) < 36;
    if (!hasModel)
        return result;

    auto file = params.getPath("GalaxyModel");
    if (!file || file->empty())
    {
        util::GetLogger()->warn("Invalid GalaxyModel path.\n");
        if (modify)
            return nullptr;
        return result;
    }
    auto path = resPath / "galaxies" / *file;
    std::error_code ec;
    if (!resPath.empty() && !std::filesystem::is_regular_file(path, ec))
        path = "galaxies" / *file;
    if (!applyModel(*result, galaxy, path) && modify)
        return nullptr;
    return result;
}

} // namespace celestia::engine
