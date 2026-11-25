// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxylight.h"

#include "galaxy.h"
#include "galaxyform.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

namespace celestia::engine
{
namespace
{

const Eigen::Vector3f OldStars(1.22f, 1.0f, .76f);
const Eigen::Vector3f YoungStars(.78f, 1.0f, 1.28f);
const Eigen::Vector3f HIIRegions(1.75f, 1.0f, 1.12f);
const Eigen::Vector3f Extinction(.76f, 1.0f, 1.34f);
constexpr std::array  DiskBulgeSigma{ .045f, .14f };

float
smooth(float low, float high, float value)
{
    float t = std::clamp((value - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

float
hash(int x, int y, int z)
{
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x8da6b343u
                      ^ static_cast<std::uint32_t>(y) * 0xd8163841u
                      ^ static_cast<std::uint32_t>(z) * 0xcb1ab31fu;
    h ^= h >> 13;
    h *= 0x85ebca6bu;
    h ^= h >> 16;
    return static_cast<float>(h & 0x00ffffffu) / 16777215.0f;
}

float
noise(const Eigen::Vector3f &p)
{
    Eigen::Vector3i cell = p.array().floor().cast<int>();
    Eigen::Array3f  f    = p.array() - cell.cast<float>().array();
    f                    = f * f * (3 - 2 * f);
    float result         = 0;
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                result += hash(cell.x() + x, cell.y() + y, cell.z() + z) * (x ? f.x() : 1 - f.x())
                          * (y ? f.y() : 1 - f.y()) * (z ? f.z() : 1 - f.z());
    return result;
}

float
surface(const GalacticForm &form, float x, float z)
{
    float u     = (x + 1) * .5f * form.surfaceWidth - .5f;
    float v     = (1 - z) * .5f * form.surfaceHeight - .5f;
    int   ix    = static_cast<int>(std::floor(u));
    int   iy    = static_cast<int>(std::floor(v));
    float tx    = u - ix;
    float ty    = v - iy;
    auto  pixel = [&](int px, int py)
    {
        return px < 0 || px >= form.surfaceWidth || py < 0 || py >= form.surfaceHeight ?
                   0.0f :
                   form.surface[py * form.surfaceWidth + px] / 255.0f;
    };
    return std::lerp(
        std::lerp(pixel(ix, iy), pixel(ix + 1, iy), tx),
        std::lerp(pixel(ix, iy + 1), pixel(ix + 1, iy + 1), tx),
        ty);
}

float
verticalMean(float center, float width, float height)
{
    auto integral = [height](float y)
    { return std::copysign(.5f * (1 - std::exp(-std::abs(y) / height)), y); };
    return (integral(center + width * .5f) - integral(center - width * .5f)) / width;
}

Eigen::Vector3f
segmentWeight(const Eigen::Vector3f &tau)
{
    Eigen::Vector3f result;
    for (int i = 0; i < 3; ++i)
        result[i] = tau[i] < .01f ? 1 - tau[i] * .5f + tau[i] * tau[i] / 6 :
                                    -std::expm1(-tau[i]) / tau[i];
    return result;
}

std::pair<float, float>
intersect(
    const Eigen::Vector3f &origin,
    const Eigen::Vector3f &direction,
    const Eigen::Vector3f &bounds)
{
    float entry = 0;
    float exit  = 1e30f;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (std::abs(direction[axis]) < 1e-12f)
        {
            if (std::abs(origin[axis]) > bounds[axis])
                return { 0, 0 };
            continue;
        }
        float a = (-bounds[axis] - origin[axis]) / direction[axis];
        float b = (bounds[axis] - origin[axis]) / direction[axis];
        entry   = std::max(entry, std::min(a, b));
        exit    = std::min(exit, std::max(a, b));
    }
    return { entry, exit };
}

} // namespace

Eigen::Vector3f
galaxyLightAxes(GalaxyType type, bool customTemplate)
{
    if (customTemplate)
        return Eigen::Vector3f::Ones();
    if (type >= GalaxyType::E0)
    {
        float axis = 1 - .1f * (static_cast<int>(type) - static_cast<int>(GalaxyType::E0));
        return Eigen::Vector3f(axis, axis, 1);
    }
    if (type == GalaxyType::Irr)
        return Eigen::Vector3f(1, .55f, .7f);
    return Eigen::Vector3f::Ones();
}

GalaxyLightModel::GalaxyLightModel(const GalacticForm &form, GalaxyType type, bool customTemplate)
{
    bool milkyWay   = customTemplate && form.isMilkyWay;
    customTemplate  = customTemplate && !milkyWay;
    bool elliptical = type >= GalaxyType::E0 && !customTemplate;
    bool irregular  = type == GalaxyType::Irr && !customTemplate;
    bool disk       = !elliptical && !irregular;
    if (elliptical)
    {
        dimensions = Eigen::Vector3i::Zero();
        halfExtent = Eigen::Vector3f::Ones();
        meanColor  = OldStars;
        analytic   = true;
        return;
    }
    separableDisk        = disk && !customTemplate;
    dimensions           = separableDisk ? Eigen::Vector3i(512, 1, 512) :
                           disk          ? Eigen::Vector3i(96, 48, 96) :
                                           Eigen::Vector3i::Constant(64);
    halfExtent           = customTemplate ? Eigen::Vector3f(1, .35f, 1) : Eigen::Vector3f::Ones();
    Eigen::Vector3f cell = 2 * halfExtent.cwiseQuotient(dimensions.cast<float>());
    voxels.resize(static_cast<std::size_t>(dimensions.prod()));

    float bulgeFraction = .25f;
    float youngFraction = .35f;
    float dustDepth     = 1.15f;
    if (type == GalaxyType::S0)
    {
        bulgeFraction = .65f;
        youngFraction = 0;
        dustDepth     = .08f;
    }
    else if (type == GalaxyType::Sa || type == GalaxyType::SBa)
    {
        bulgeFraction = .45f;
        youngFraction = .18f;
        dustDepth     = 1.0f;
    }
    else if (type == GalaxyType::Sc || type == GalaxyType::SBc)
    {
        bulgeFraction = .12f;
        youngFraction = .55f;
        dustDepth     = 1.25f;
    }
    if (milkyWay)
    {
        bulgeFraction = .15f;
        youngFraction = .25f;
    }
    if (customTemplate)
    {
        bulgeFraction = 0;
        if (type >= GalaxyType::E0)
        {
            youngFraction = 0;
            dustDepth     = 0;
        }
    }

    struct Surface
    {
        float old;
        float young;
        float dust;
        float hii;
    };
    std::vector<Surface> diskWeights(dimensions.x() * dimensions.z());
    double               oldSum   = 0;
    double               youngSum = 0;
    if (disk)
    {
        for (int z = 0; z < dimensions.z(); ++z)
            for (int x = 0; x < dimensions.x(); ++x)
            {
                float px     = -1 + (x + .5f) * cell.x();
                float pz     = -1 + (z + .5f) * cell.z();
                float radial = std::hypot(px, pz);
                float taper  = 1 - smooth(.82f, .95f, radial);
                float old;
                float young;
                float dust;
                float hii = 0;
                if (customTemplate)
                {
                    hii = .12f * smooth(.65f, .9f, noise(Eigen::Vector3f(px * 47, 11, pz * 47)));
                    old = young           = surface(form, px, pz) * taper;
                    constexpr float angle = .075f;
                    dust                  = surface(
                               form,
                               std::cos(angle) * px - std::sin(angle) * pz,
                               std::sin(angle) * px + std::cos(angle) * pz)
                           * taper;
                }
                else if (type == GalaxyType::S0)
                {
                    taper = (1 - smooth(.5f, .98f, radial)) * (1 - smooth(.84f, .93f, radial));
                    old   = std::exp(-radial / .22f) * taper;
                    young = 0;
                    dust  = .15f * std::exp(-radial / .4f) * taper;
                }
                else
                {
                    bool  barred = type >= GalaxyType::SBa && type <= GalaxyType::SBc;
                    float pitch  = type == GalaxyType::Sa || type == GalaxyType::SBa ? .24f :
                                   type == GalaxyType::Sc || type == GalaxyType::SBc ? .48f :
                                                                                       .35f;
                    float start  = barred ? .27f : .10f;
                    if (milkyWay)
                        pitch = .24f;
                    float           barAngle = milkyWay ? .47f : 0;
                    float           theta    = std::atan2(pz, px) - barAngle;
                    Eigen::Vector3f position(px, 0, pz);
                    float           coarse   = noise(position * 5 + Eigen::Vector3f(7, 13, 3));
                    float           medium   = noise(position * 13 + Eigen::Vector3f(19, 5, 11));
                    float           fine     = noise(position * 35 + Eigen::Vector3f(3, 17, 7));
                    float           clusters = noise(position * 131 + Eigen::Vector3f(23, 3, 29));
                    float           perturbation = .85f * (coarse - .5f) + .3f * (medium - .5f);
                    float           phase
                        = (milkyWay ? 4 : 2)
                          * (theta - std::log(std::max(radial, start) / start) / std::tan(pitch)
                             + perturbation);
                    float arms        = std::exp((1.3f + 1.8f * medium) * (std::cos(phase) - 1));
                    float branchPhase = phase + 3.5f * radial + .7f * (coarse - .5f);
                    float branches
                        = std::exp(3 * (std::cos(branchPhase) - 1)) * smooth(.25f, .55f, radial);
                    float armStart = smooth(start * .65f, start * 1.4f, radial);
                    float gas      = std::exp(
                        2.4f * (coarse - .5f) + 1.6f * (medium - .5f) + .8f * (fine - .5f));
                    float complexes
                        = .6f + 1.2f * smooth(.32f, .8f, medium) + .8f * smooth(.6f, .85f, fine);
                    float clusterLight = 3 * std::pow(smooth(.6f, .9f, clusters), 2);
                    float asymmetry   = 1 + .16f * std::cos(theta + .8f) * smooth(.1f, .6f, radial);
                    float outerRadius = radial * (1 + .05f * std::sin(3 * theta + 2 * coarse));
                    taper = (1 - smooth(.5f, .98f, outerRadius)) * (1 - smooth(.84f, .93f, radial));
                    float dustArms     = std::exp(20 * (std::cos(phase + .3f + .3f * medium) - 1));
                    float dustBranches = std::exp(18 * (std::cos(branchPhase + .3f) - 1));
                    float filaments    = std::exp(-35 * std::abs(fine - .5f));
                    float barX         = px * std::cos(barAngle) + pz * std::sin(barAngle);
                    float barZ         = pz * std::cos(barAngle) - px * std::sin(barAngle);
                    float bar
                        = barred ?
                              std::exp(
                                  -.5f
                                  * (barX * barX / (.24f * .24f) + barZ * barZ / (.065f * .065f))) :
                              0;
                    old = (std::exp(-radial / (milkyWay ? .17f : .22f)) * (1 + .28f * arms * gas)
                               * asymmetry
                           + .4f * bar)
                          * taper;
                    young = std::exp(-radial / .28f) * armStart * gas * asymmetry * taper
                            * ((.06f + arms + .32f * branches) * complexes
                               + (arms + .3f * branches) * clusterLight);
                    dust = std::exp(-radial / .32f)
                           * (.2f + 4 * dustArms + 1.4f * dustBranches
                              + .8f * filaments * (arms + .3f * branches))
                           * armStart * std::pow(gas, .8f) * taper;
                    hii = .7f * smooth(.68f, .88f, clusters) * smooth(.45f, .75f, medium);
                }
                diskWeights[z * dimensions.x() + x] = { old, young, dust, hii };
                oldSum += old * cell.x() * cell.z();
                youngSum += young * cell.x() * cell.z();
            }
    }
    float oldNormalization   = oldSum > 0 ? static_cast<float>(1 / oldSum) : 0;
    float youngNormalization = youngSum > 0 ? static_cast<float>(1 / youngSum) : 0;
    if (separableDisk)
    {
        this->bulgeFraction = bulgeFraction;
        scaleHeights        = milkyWay ?
                                  Eigen::Vector3f(.012f, .004f, .002f) :
                                  Eigen::Vector3f(type == GalaxyType::S0 ? .045f : .035f, .02f, .012f);
        constexpr std::array bulgeWeights{ .2f, .8f };
        for (int i = 0; i < 2; ++i)
        {
            double        sigma     = DiskBulgeSigma[i];
            double        mass      = 0;
            constexpr int intervals = 256;
            for (int j = 1; j < intervals; ++j)
            {
                double r = static_cast<double>(j) / intervals;
                mass += (j % 2 == 0 ? 2 : 4) * r * r * std::exp(-.5 * r * r / (sigma * sigma))
                        * (1 - smooth(.7f, .95f, static_cast<float>(r)));
            }
            mass *= 4 * std::numbers::pi / (3 * intervals);
            bulgeCoefficients[i] = static_cast<float>(bulgeFraction * bulgeWeights[i] / mass);
        }
        Eigen::Vector3d color = OldStars.cast<double>() * bulgeFraction;
        for (std::size_t i = 0; i < voxels.size(); ++i)
        {
            const auto &column = diskWeights[i];
            float old   = (1 - bulgeFraction) * (1 - youngFraction) * column.old * oldNormalization;
            float young = (1 - bulgeFraction) * youngFraction * column.young * youngNormalization;
            float hii   = young * youngFraction * column.hii;
            voxels[i]   = Eigen::Vector4f(old, young - hii, hii, dustDepth * column.dust);
            color += (OldStars * old + YoungStars * (young - hii) + HIIRegions * hii).cast<double>()
                     * static_cast<double>(cell.x() * cell.z());
        }
        meanColor = color.cast<float>();
        dusty     = dustDepth > 0;
        return;
    }
    double          green      = 0;
    Eigen::Vector3d totalColor = Eigen::Vector3d::Zero();
    for (int z = 0; z < dimensions.z(); ++z)
        for (int y = 0; y < dimensions.y(); ++y)
            for (int x = 0; x < dimensions.x(); ++x)
            {
                Eigen::Vector3f p
                    = -halfExtent
                      + (Eigen::Vector3f(x, y, z).array() + .5f).matrix().cwiseProduct(cell);
                float           r2   = p.squaredNorm();
                float           edge = 1 - smooth(.82f, .95f, std::sqrt(r2));
                Eigen::Vector3f emission;
                float           extinction = 0;
                if (irregular)
                {
                    float density = 0;
                    float young   = 0;
                    for (int clump = 0; clump < 18; ++clump)
                    {
                        Eigen::Vector3f center(
                            hash(clump, 1, 0) - .5f,
                            hash(clump, 2, 0) - .5f,
                            hash(clump, 3, 0) - .5f);
                        center *= 1.2f;
                        float sigma = .07f + .11f * hash(clump, 4, 0);
                        float value = std::exp(-.5f * (p - center).squaredNorm() / (sigma * sigma));
                        density += value;
                        young += value * hash(clump, 5, 0);
                    }
                    float structure = .55f + .3f * noise(p * 13) + .15f * noise(p * 29);
                    density         = (density * structure + .08f * std::exp(-4 * r2)) * edge;
                    Eigen::Vector3f tint
                        = (YoungStars * .8f + HIIRegions * .2f) * .8f + OldStars * .2f;
                    emission = density
                               * (tint + Eigen::Vector3f(.05f, 0, -.05f) * std::min(young, 1.0f));
                }
                else
                {
                    const auto &column = diskWeights[z * dimensions.x() + x];
                    float       old
                        = column.old * oldNormalization
                          * verticalMean(p.y(), cell.y(), type == GalaxyType::S0 ? .045f : .035f);
                    float young
                        = column.young * youngNormalization * verticalMean(p.y(), cell.y(), .02f);
                    Eigen::Vector3f youngColor
                        = YoungStars + youngFraction * column.hii * (HIIRegions - YoungStars);
                    float bulge = (.2f * std::exp(-.5f * r2 / (.045f * .045f)) / std::pow(.045f, 3)
                                   + .8f * std::exp(-.5f * r2 / (.14f * .14f)) / std::pow(.14f, 3))
                                  / std::pow(2 * std::numbers::pi_v<float>, 1.5f);
                    emission = ((1 - bulgeFraction)
                                    * ((1 - youngFraction) * old * OldStars
                                       + youngFraction * young * youngColor)
                                + bulgeFraction * bulge * OldStars)
                               * edge;
                    Eigen::Vector3f dustPosition(p.x(), std::abs(p.y()), p.z());
                    float           dustStructure
                        = .45f + .35f * noise(dustPosition * 23) + .2f * noise(dustPosition * 57);
                    extinction = dustDepth * column.dust * dustStructure
                                 * verticalMean(p.y(), cell.y(), .015f) * edge;
                }
                // Padding keeps trilinear support inside the declared box.
                if (x == 0 || y == 0 || z == 0 || x == dimensions.x() - 1 || y == dimensions.y() - 1
                    || z == dimensions.z() - 1)
                {
                    emission.setZero();
                    extinction = 0;
                }
                auto &voxel     = voxels[(z * dimensions.y() + y) * dimensions.x() + x];
                voxel.head<3>() = emission;
                voxel.w()       = extinction;
                green += emission.y();
                totalColor += emission.cast<double>();
                dusty = dusty || extinction > 0;
            }
    if (green == 0)
    {
        meanColor.setZero();
        return;
    }
    float normalization = static_cast<float>(1 / (green * cell.prod()));
    meanColor           = (totalColor / green).cast<float>();
    for (auto &voxel : voxels) voxel.head<3>() *= normalization;
}

Eigen::Vector4f
GalaxyLightModel::sample(const Eigen::Vector3f &p, float stellarWeight) const
{
    if (separableDisk)
    {
        if ((p.cwiseAbs().array() > halfExtent.array()).any())
            return Eigen::Vector4f::Zero();
        Eigen::Vector2f texel(
            (p.x() + 1) * .5f * dimensions.x() - .5f,
            (p.z() + 1) * .5f * dimensions.z() - .5f);
        Eigen::Vector2i base     = texel.array().floor().cast<int>();
        Eigen::Vector2f fraction = texel - base.cast<float>();
        Eigen::Vector4f column   = Eigen::Vector4f::Zero();
        for (int z = 0; z < 2; ++z)
            for (int x = 0; x < 2; ++x)
            {
                int ix = std::clamp(base.x() + x, 0, dimensions.x() - 1);
                int iz = std::clamp(base.y() + z, 0, dimensions.z() - 1);
                column += voxels[iz * dimensions.x() + ix] * (x ? fraction.x() : 1 - fraction.x())
                          * (z ? fraction.y() : 1 - fraction.y());
            }
        auto vertical = [&](float height)
        {
            return std::exp(-std::abs(p.y()) / height)
                   / (2 * height * (1 - std::exp(-halfExtent.y() / height)));
        };
        float bulge = 0;
        for (int i = 0; i < 2; ++i)
            bulge += bulgeCoefficients[i]
                     * std::exp(-.5f * p.squaredNorm() / (DiskBulgeSigma[i] * DiskBulgeSigma[i]));
        bulge *= 1 - smooth(.7f, .95f, p.norm());
        Eigen::Vector4f result;
        result.head<3>() = stellarWeight
                               * (OldStars * (column.x() * vertical(scaleHeights.x()) + bulge)
                                  + YoungStars * column.y() * vertical(scaleHeights.y()))
                           + HIIRegions * column.z() * vertical(scaleHeights.y());
        result.w() = column.w() * vertical(scaleHeights.z());
        return result;
    }
    if (analytic)
    {
        Eigen::Vector3f coefficients = ellipticalCoefficients();
        float           density      = 0;
        if (p.squaredNorm() < 1)
            for (int i = 0; i < 3; ++i)
                density += coefficients[i]
                           * std::exp(
                               -.5f * p.squaredNorm() / (EllipticalSigma[i] * EllipticalSigma[i]));
        Eigen::Vector4f result;
        result << OldStars * density, 0;
        return result;
    }
    if ((p.cwiseAbs().array() > halfExtent.array()).any())
        return Eigen::Vector4f::Zero();
    Eigen::Vector3f texel
        = ((p.cwiseQuotient(halfExtent).array() + 1) * .5f * dimensions.cast<float>().array() - .5f)
              .matrix();
    Eigen::Vector3i base   = texel.array().floor().cast<int>();
    Eigen::Vector3f f      = texel - base.cast<float>();
    Eigen::Vector4f result = Eigen::Vector4f::Zero();
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
            {
                Eigen::Vector3i index = (base + Eigen::Vector3i(x, y, z))
                                            .cwiseMax(0)
                                            .cwiseMin((dimensions.array() - 1).matrix());
                float weight
                    = (x ? f.x() : 1 - f.x()) * (y ? f.y() : 1 - f.y()) * (z ? f.z() : 1 - f.z());
                result
                    += weight
                       * voxels
                           [(index.z() * dimensions.y() + index.y()) * dimensions.x() + index.x()];
            }
    return result;
}

Eigen::Vector3f
GalaxyLightModel::integrate(
    const Eigen::Vector3f &origin,
    const Eigen::Vector3f &direction,
    int                    maxSteps,
    float                  stellarCompletenessDistance) const
{
    if (analytic)
    {
        double a            = direction.squaredNorm();
        double b            = origin.dot(direction);
        double c            = origin.squaredNorm() - 1;
        double discriminant = b * b - a * c;
        if (discriminant <= 0)
            return Eigen::Vector3f::Zero();
        double entry = std::max(0.0, (-b - std::sqrt(discriminant)) / a);
        double exit  = (-b + std::sqrt(discriminant)) / a;
        if (entry >= exit)
            return Eigen::Vector3f::Zero();
        double transverse   = std::max(0.0, origin.squaredNorm() - b * b / a);
        auto   coefficients = ellipticalCoefficients();
        double light        = 0;
        for (int i = 0; i < 3; ++i)
        {
            double sigma = EllipticalSigma[i];
            double scale = std::sqrt(a / 2) / sigma;
            light += coefficients[i] * std::exp(-.5 * transverse / (sigma * sigma)) * sigma
                     * std::sqrt(std::numbers::pi / (2 * a))
                     * (std::erf((exit + b / a) * scale) - std::erf((entry + b / a) * scale));
        }
        return OldStars * static_cast<float>(light);
    }
    auto [entry, exit] = intersect(origin, direction, halfExtent);
    if (entry >= exit)
        return Eigen::Vector3f::Zero();
    Eigen::Vector3f texelRate
        = direction.cwiseAbs().cwiseProduct(dimensions.cast<float>()).cwiseQuotient(2 * halfExtent);
    if (separableDisk)
        texelRate.y() = std::abs(direction.y()) * 96 / (2 * halfExtent.y());
    int steps = std::clamp(
        static_cast<int>(std::ceil((exit - entry) * texelRate.maxCoeff())),
        16,
        std::clamp(maxSteps, 16, MaxSteps));
    float ds = (exit - entry) / steps;
    // Concentrate disk samples near its plane without clipping the extended bulge.
    bool  warped    = separableDisk && std::abs(direction.y()) * (exit - entry) > 1e-4f;
    float warpScale = std::min(.035f, 2 * scaleHeights.z());
    float first     = warped ? std::asinh((origin.y() + direction.y() * entry) / warpScale) : 0;
    float last      = warped ? std::asinh((origin.y() + direction.y() * exit) / warpScale) : 0;
    float previous  = entry;
    Eigen::Vector3f light        = Eigen::Vector3f::Zero();
    Eigen::Vector3f transmission = Eigen::Vector3f::Ones();
    for (int i = 0; i < steps; ++i)
    {
        float distance = entry + (i + .5f) * ds;
        if (warped)
        {
            float next = i + 1 == steps ?
                             exit :
                             (warpScale * std::sinh(std::lerp(first, last, (i + 1.0f) / steps))
                              - origin.y())
                                 / direction.y();
            ds         = next - previous;
            distance   = (previous + next) * .5f;
            previous   = next;
        }
        float stellarWeight = 1;
        if (separableDisk && stellarCompletenessDistance > 0)
        {
            float limit
                = -5
                  * std::log10(
                      std::max(distance * direction.norm() / stellarCompletenessDistance, 1e-8f));
            stellarWeight = .9f * .5f * std::erfc(limit / (1.5f * std::sqrt(2.0f)))
                            + .1f * .5f * std::erfc((limit - 5) / (1.5f * std::sqrt(2.0f)));
        }
        Eigen::Vector4f voxel = sample(origin + direction * distance, stellarWeight);
        Eigen::Vector3f tau   = Extinction * (voxel.w() * ds);
        light += voxel.head<3>().cwiseProduct(transmission).cwiseProduct(segmentWeight(tau)) * ds;
        transmission = transmission.cwiseProduct((-tau.array()).exp().matrix());
    }
    return light;
}

Eigen::Vector3f
GalaxyLightModel::ellipticalCoefficients()
{
    static const Eigen::Vector3f result = []
    {
        Eigen::Vector3f      coefficients;
        constexpr std::array weights{ .12, .33, .55 };
        for (int i = 0; i < 3; ++i)
        {
            double sigma = EllipticalSigma[i];
            double mass
                = std::erf(1 / (std::sqrt(2.0) * sigma))
                  - std::sqrt(2 / std::numbers::pi) / sigma * std::exp(-.5 / (sigma * sigma));
            coefficients[i] = static_cast<float>(
                weights[i] / (mass * std::pow(2 * std::numbers::pi, 1.5) * sigma * sigma * sigma));
        }
        return coefficients;
    }();
    return result;
}

Eigen::Vector3f
GalaxyLightModel::projectedLight(const Eigen::Vector3f &direction, int samples) const
{
    Eigen::Vector3f view     = direction.normalized();
    Eigen::Vector3f u        = view.unitOrthogonal();
    Eigen::Vector3f v        = view.cross(u);
    Eigen::Vector3d total    = Eigen::Vector3d::Zero();
    float           width    = std::min(1.0f, u.cwiseAbs().dot(halfExtent));
    float           height   = std::min(1.0f, v.cwiseAbs().dot(halfExtent));
    int             columns  = samples * (separableDisk && std::abs(u.y()) > .8f ? 2 : 1);
    int             rows     = samples * (separableDisk && std::abs(v.y()) > .8f ? 2 : 1);
    auto            interval = [&](int i, int count, float extent, bool warped)
    {
        float a = -1 + 2.0f * i / count;
        float b = -1 + 2.0f * (i + 1) / count;
        if (warped)
        {
            float scale = scaleHeights.x() + .3f * std::abs(view.y());
            float limit = std::asinh(extent / scale);
            return std::pair{ scale * std::sinh(a * limit), scale * std::sinh(b * limit) };
        }
        return std::pair{ extent * a, extent * b };
    };
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < columns; ++x)
        {
            auto [left, right]
                = interval(x, columns, width, separableDisk && std::abs(u.y()) > .8f);
            auto [bottom, top] = interval(y, rows, height, separableDisk && std::abs(v.y()) > .8f);
            Eigen::Vector3f origin
                = u * ((left + right) * .5f) + v * ((bottom + top) * .5f) + 2 * view;
            total += integrate(origin, -view).cast<double>()
                     * static_cast<double>((right - left) * (top - bottom));
        }
    return total.cast<float>();
}

Eigen::Vector3f
GalaxyLightModel::distantLight(const Eigen::Vector3f &direction)
{
    if (!dusty)
        return meanColor;
    auto value = [&](int x, int y) -> const Eigen::Vector3f &
    {
        int index = y * AzimuthSamples + x;
        if (!distantReady[index])
        {
            float mu = static_cast<float>(y) / (InclinationSamples - 1);
            mu *= mu;
            float phi = 2 * std::numbers::pi_v<float> * x / AzimuthSamples;
            float r   = std::sqrt(1 - mu * mu);
            distant[index]
                = projectedLight(Eigen::Vector3f(r * std::cos(phi), mu, r * std::sin(phi)), 32);
            distantReady[index] = true;
        }
        return distant[index];
    };
    Eigen::Vector3f view = direction.normalized();
    float           phi  = std::atan2(view.z(), view.x()) / (2 * std::numbers::pi_v<float>);
    float           x    = (phi - std::floor(phi)) * AzimuthSamples;
    float y  = std::sqrt(std::clamp(std::abs(view.y()), 0.0f, 1.0f)) * (InclinationSamples - 1);
    int   ix = static_cast<int>(x) % AzimuthSamples;
    int   iy = std::min(static_cast<int>(y), InclinationSamples - 2);
    float tx = x - std::floor(x);
    float ty = y - iy;
    return ((1 - ty) * ((1 - tx) * value(ix, iy) + tx * value((ix + 1) % AzimuthSamples, iy))
            + ty * ((1 - tx) * value(ix, iy + 1) + tx * value((ix + 1) % AzimuthSamples, iy + 1)))
        .eval();
}

} // namespace celestia::engine
