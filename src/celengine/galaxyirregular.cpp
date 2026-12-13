// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxylight.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace celestia::engine
{
namespace
{
// Illustrative green-light fractions, not stellar mass fractions.
constexpr float OldFraction = .40f;
constexpr float YoungFraction = .55f;
constexpr float GasFraction = 1 - OldFraction - YoungFraction;
}

Eigen::Vector3f
GalaxyLightModel::irregularColor()
{
    return OldFraction * OldStars + YoungFraction * YoungStars + GasFraction * HIIRegions;
}

void
GalaxyLightModel::buildIrregular(unsigned int pattern)
{
    std::mt19937 rng(pattern);
    auto random = [&rng]() { return static_cast<float>(rng() >> 8) / 16777216.f; };
    auto scatter = [&]() -> Eigen::Vector3f
    {
        auto draw = [&]() { return random() + random() - 1.f; };
        return { draw(), draw(), draw() };
    };
    const int n = dimensions.x();
    const float step = 2.f / n;
    auto cell = [&](int x, int y, int z) -> Eigen::Vector4f& { return voxels[(z * n + y) * n + x]; };

    // LITTLE THINGS (Zhang et al. 2012): down-bending older population,
    // with recent star formation usually more centrally concentrated.
    const float offset = .32f * (random() - .5f);
    const float bar = pattern % 2 == 0 ? 1.8f : 1.f;
    for (int z = 0; z < n; ++z)
    {
        for (int y = 0; y < n; ++y)
        {
            for (int x = 0; x < n; ++x)
            {
                Eigen::Vector3f p = (Eigen::Vector3f(x, y, z).array() + .5f) * step - 1.f;
                float r = p.norm();
                float edge = std::clamp((.96f - r) / .32f, 0.f, 1.f);
                float old = std::exp(-r / .27f - 5.f * std::max(0.f, r - .60f));
                p.z() -= offset;
                p.y() *= 2.f;
                p.x() *= bar;
                float young = .38f * std::exp(-p.norm() / .21f);
                cell(x, y, z) = { old, young, 0.f, edge * edge * (3 - 2 * edge) };
            }
        }
    }

    // Group compact associations into larger complexes. Deposit only into
    // nearby cells instead of evaluating every association along every ray.
    for (int i = 0; i < 64; ++i)
    {
        Eigen::Vector3f center;
        do
        {
            center = scatter() * .68f;
            center.y() *= .36f;
            center.x() /= bar;
        } while (center.squaredNorm() > .49f);
        center.z() += offset;
        float strength = .12f + 3.f * std::pow(random(), 3.f);
        for (int j = 0; j < 16; ++j)
        {
            Eigen::Vector3f p = center + .16f * scatter();
            Eigen::Vector3i index = ((p.array() + 1) / step).cast<int>();
            if ((index.array() < 0).any() || (index.array() >= n).any())
                continue;
            auto& voxel = cell(index.x(), index.y(), index.z());
            voxel.y() += strength;
            if (j == 0 && i % 3 == 0)
                voxel.z() += strength;
        }
    }

    Eigen::Vector3d sums = Eigen::Vector3d::Zero();
    for (auto& voxel : voxels)
    {
        voxel.head<3>() *= voxel.w();
        sums += voxel.head<3>().cast<double>();
    }
    Eigen::Vector3f weights(OldFraction, YoungFraction, GasFraction);
    weights = weights.cwiseQuotient(sums.cast<float>() * (step * step * step));
    for (auto& voxel : voxels)
    {
        Eigen::Vector3f light = weights.cwiseProduct(voxel.head<3>());
        voxel.head<3>() = OldStars * light.x() + YoungStars * light.y() + HIIRegions * light.z();
        voxel.w() = 0.f;
    }
    meanColor = irregularColor();
}

} // namespace celestia::engine
