// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxylight.h"

#include "galaxy.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

namespace celestia::engine
{
const Eigen::Vector3f GalaxyLightModel::OldStars(1.22f, 1.0f, .76f);
const Eigen::Vector3f GalaxyLightModel::YoungStars(.78f, 1.0f, 1.28f);
const Eigen::Vector3f GalaxyLightModel::HIIRegions(1.75f, 1.0f, 1.12f);

namespace
{

const Eigen::Vector3f Extinction(.76f, 1.0f, 1.34f);

struct SersicFit
{
    GalaxyLightModel::Components sigma;
    GalaxyLightModel::Components weights;
};

// Least-squares fits in log projected intensity to exp(-bn * (R / Re)^(1/n)).
// Sigmas are in catalog radii; weights are flux fractions after spherical truncation.
// Ellipticals: n=4, Re=0.25, fit at 250 log-spaced radii in [0.003, 1.25].
// The catalog radius is an isophote, not a sharp edge. Keep the Gaussian
// tails out to 12.5 Re, over 4.5 sigma for the widest component.
constexpr SersicFit Elliptical{
    { .00280252f, .00692911f, .01614889f, .03571096f, .07527623f, .15219523f, .30284357f, .68738880f },
    { .00379360f, .01385457f, .03962268f, .08827380f, .15306815f, .20799881f, .23590165f, .25748674f }
};

// Graham & Worley (2008), tables 3-4: K-band median n, Re/h and log10(B/D)
// as structural priors, not optical colors. Spiral bulges fit at 250
// log-spaced radii from .003 to .55, with disk scale h below.
constexpr SersicFit BulgeS0{ // n=1.67, Re=.12*.22
    { .00217214f, .00430156f, .00791203f, .01365836f, .02230684f, .03492585f, .05400647f, .08806389f },
    { .00931679f, .03504469f, .09595610f, .18575841f, .24997622f, .23301425f, .14633322f, .04460032f }
};
constexpr SersicFit BulgeSa{ // n=2.56, Re=.31*.30
    { .00255053f, .00573285f, .01203956f, .02382779f, .04471446f, .08033412f, .14273875f, .28205344f },
    { .00395040f, .01584444f, .04813523f, .10934342f, .18458002f, .23346709f, .23293660f, .17174280f }
};
constexpr SersicFit BulgeSb{ // n=2, Re=.21*.30
    { .00278841f, .00641826f, .01346236f, .02607743f, .04713970f, .08055986f, .13401803f, .23552026f },
    { .00497736f, .02376285f, .07757302f, .17078836f, .25109667f, .24682554f, .16425344f, .06072276f }
};
constexpr SersicFit BulgeSc{ // n=1.78, Re=.22*.30
    { .00291972f, .00680739f, .01429946f, .02749032f, .04897601f, .08207963f, .13334793f, .22611092f },
    { .00347228f, .01920758f, .07041207f, .16858937f, .26028087f, .25869621f, .16566340f, .05367823f }
};

double
gaussianVolume(double s, double radius)
{
    double x = radius / s;
    double mass = std::erf(x / std::sqrt(2.0)) - std::sqrt(2 / std::numbers::pi) * x * std::exp(-.5 * x * x);
    return mass * std::pow(2 * std::numbers::pi, 1.5) * s * s * s;
}

GalaxyLightModel::Components
normalizedCoefficients(const SersicFit &fit, double radius, double fraction)
{
    GalaxyLightModel::Components result;
    for (std::size_t i = 0; i < result.size(); ++i)
    {
        result[i] = static_cast<float>(fraction * fit.weights[i] / gaussianVolume(fit.sigma[i], radius));
    }
    return result;
}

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
noise2D(float px, float pz, int seedY)
{
    // Blend scattered knots with round kernels rather than interpolating square cells.
    int cx = static_cast<int>(std::floor(px + .5f));
    int cz = static_cast<int>(std::floor(pz + .5f));
    float sum = 0;
    float weight = 0;
    for (int z = cz - 1; z <= cz + 1; ++z)
    {
        for (int x = cx - 1; x <= cx + 1; ++x)
        {
            float dx = px - x + .5f * (hash(x, seedY + 32, z) - .5f);
            float dz = pz - z + .5f * (hash(x, seedY + 64, z) - .5f);
            float t = std::max(0.0f, 1.25f * 1.25f - dx * dx - dz * dz);
            float w = t * t * t;
            sum += w * hash(x, seedY, z);
            weight += w;
        }
    }
    return sum / weight;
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
galaxyLightAxes(GalaxyType type, float absoluteMagnitude)
{
    if (type >= GalaxyType::E0)
    {
        float axis = 1 - .1f * (static_cast<int>(type) - static_cast<int>(GalaxyType::E0));
        return Eigen::Vector3f(axis, axis, 1);
    }
    if (type == GalaxyType::Irr)
    {
        // Local Volume B-band shape bins (Roychowdhury et al. 2013).
        // deepsky.pl inclines disks about Z, the projected major axis.
        if (absoluteMagnitude < -14.8f)
            return { .8f, .2f, 1 };
        if (absoluteMagnitude < -12.6f)
            return { .7f, .4f, 1 };
        return { 1, .5f, 1 };
    }
    return Eigen::Vector3f::Ones();
}

Eigen::Vector3f
galaxyLightBounds(GalaxyType type)
{
    if (type >= GalaxyType::E0)
        return Eigen::Vector3f::Constant(GalaxyModel::EllipticalExtent);
    if (type == GalaxyType::Irr)
        return Eigen::Vector3f::Ones();
    return { GalaxyModel::DiskExtent, 1.125f, GalaxyModel::DiskExtent };
}

Eigen::Vector3f
galaxyReferenceDirection(const Eigen::Vector3d &toSun, double radius)
{
    // A sightline from inside the host is not an external inclination measurement.
    if (toSun.squaredNorm() <= radius * radius)
        return Eigen::Vector3f::UnitY();
    return toSun.normalized().cast<float>();
}

void
GalaxyLightModel::filteredSpheroid(float pixelWidth, Components &widths, Components &amplitudes) const
{
    // Keep unresolved cores at least 0.6 samples wide (sigma), conserving truncated flux.
    widths = sigma;
    amplitudes = coefficients;
    float minWidth = .6f * pixelWidth;
    if (minWidth <= sigma.front())
        return;

    double volume = gaussianVolume(minWidth, spheroidRadius());
    for (std::size_t i = 0; i < sigma.size() && sigma[i] < minWidth; ++i)
    {
        widths[i] = minWidth;
        amplitudes[i] = static_cast<float>(coefficients[i] * gaussianVolume(sigma[i], spheroidRadius()) / volume);
    }
}

GalaxyLightModel::GalaxyLightModel(GalaxyType type, const GalaxyProfile& profile)
    : halfExtent(galaxyLightBounds(type))
{
    if (type >= GalaxyType::E0)
    {
        dimensions = Eigen::Vector3i::Zero();
        sigma = Elliptical.sigma;
        coefficients = normalizedCoefficients(Elliptical, spheroidRadius(), 1);
        meanColor  = OldStars;
        analytic   = true;
        return;
    }
    separableDisk        = type != GalaxyType::Irr;
    constexpr float extent = GalaxyModel::DiskExtent;
    constexpr int side = static_cast<int>(512 * extent);
    dimensions           = separableDisk ? Eigen::Vector3i(side, 1, side) : Eigen::Vector3i::Constant(64);
    Eigen::Vector3f cell = 2 * halfExtent.cwiseQuotient(dimensions.cast<float>());
    voxels.resize(static_cast<std::size_t>(dimensions.prod()));

    const SersicFit *bulgeFit = &BulgeSb;
    float effectiveRadius = .21f * .30f;
    bulgeFraction = separableDisk ? .20076001f : 0;
    float youngFraction = .38f;
    float dustDepth     = 1.35f;
    if (type == GalaxyType::S0)
    {
        bulgeFit = &BulgeS0;
        effectiveRadius = .12f * .22f;
        bulgeFraction = .22384543f;
        youngFraction = 0;
        dustDepth     = .08f;
    }
    else if (type == GalaxyType::Sa || type == GalaxyType::SBa)
    {
        bulgeFit = &BulgeSa;
        effectiveRadius = .31f * .30f;
        bulgeFraction = .31369974f;
        youngFraction = .22f;
        dustDepth     = 1.0f;
    }
    else if (type == GalaxyType::Sc || type == GalaxyType::SBc)
    {
        bulgeFit = &BulgeSc;
        effectiveRadius = .22f * .30f;
        bulgeFraction = .08011834f;
        youngFraction = .55f;
        dustDepth     = 1.5f;
    }
    if (separableDisk)
    {
        dustDepth *= profile.dustMultiplier;
        diskScale = profile.diskScale > 0 ? profile.diskScale : (type == GalaxyType::S0 ? .22f : .30f);
        // Down-bending disks (Pohlen et al. 2002): steepen beyond ~2.5
        // scale lengths rather than terminating the disk at an isophote.
        auto outerDisk = [this](float r)
        {
            float beyond = std::max(0.f, r - std::min(2.5f * diskScale, .75f));
            return std::exp(-3 * beyond / diskScale);
        };
        const bool branched = profile.branchedArms;
        const int field = branched ? 101 : 0;
        constexpr float diskRadius = 1.2f;
        if (profile.bulgeFraction >= 0)
            bulgeFraction = profile.bulgeFraction;
        for (int z = 0; z < dimensions.z(); ++z)
        {
            float pz = -extent + (z + .5f) * cell.z();
            for (int x = 0; x < dimensions.x(); ++x)
            {
                float px     = -extent + (x + .5f) * cell.x();
                float radial = std::hypot(px, pz);
                if (radial >= diskRadius)
                {
                    voxels[z * dimensions.x() + x].setZero();
                    continue;
                }
                float taper = 1 - smooth(.9f, diskRadius, radial);
                float old;
                float young;
                float dust;
                float hii = 0;
                if (type == GalaxyType::S0)
                {
                    taper *= outerDisk(radial);
                    old   = std::exp(-radial / diskScale) * taper;
                    young = 0;
                    dust  = .15f * std::exp(-radial / .4f) * taper;
                }
                else
                {
                    bool  barred = type >= GalaxyType::SBa && type <= GalaxyType::SBc;
                    float pitch  = type == GalaxyType::Sa || type == GalaxyType::SBa ? .15f :
                                   type == GalaxyType::Sc || type == GalaxyType::SBc ? .32f :
                                                                                       .20f;
                    float start  = barred ? .33f : .10f;
                    float theta        = std::atan2(pz, px);
                    float coarse       = noise2D(px * 5 + 7, pz * 5 + 3, field + 13);
                    float medium       = noise2D(px * 13 + 19, pz * 13 + 11, field + 5);
                    // Warp each finer grid with larger structures so knots don't line up in rows.
                    float fine = noise2D(px * 35 + 3 + 2 * coarse, pz * 35 + 7 + 2 * medium, field + 17);
                    float superfine = noise2D(px * 85 + 31 + 2 * medium, pz * 85 + 19 + 2 * fine, field + 7);
                    float clusters = noise2D(px * 145 + 23 + 2 * fine, pz * 145 + 29 + superfine, field + 3);
                    float armStart = smooth(start * .55f, start * 1.15f, radial);
                    float turn = std::log(std::max(radial, start) / start) / std::tan(pitch);
                    // Ease out of the bar before winding more tightly in the outer disk.
                    float winding = turn * (.72f + .34f * radial);
                    float bend = .32f * std::sin(theta + 5 * radial) + .65f * (coarse - .5f)
                                 + .22f * (medium - .5f);
                    float phase = 2 * (theta - winding + bend * smooth(start, start + .18f, radial));
                    // Gaussian (n=0.5) cross-arm profile with linear widening, adapted from
                    // Chugunov et al. (2025), arXiv:2504.11642. Widths are visual estimates.
                    // Near either ridge, half the phase is the angular offset from the arm.
                    float offset = radial * std::sin(pitch) * std::sin(.5f * phase);
                    float sigma = .009f + (branched ? .052f : .075f) * radial;
                    float distance = offset / sigma;
                    float stellarArm = std::exp(-.5f * distance * distance);
                    float arms = std::exp(-1.15f * distance * distance);
                    float split = branched ? smooth(start, start + .23f, radial) : smooth(.20f, .58f, radial);
                    float branchPhase = phase - split * (2.6f + 1.6f * (coarse - .5f));
                    split *= branched ? .45f + .55f * smooth(.2f, .7f, medium) : smooth(.15f, .65f, coarse);
                    float branches
                        = std::exp(6 * (std::cos(branchPhase) - 1)) * split;
                    if (branched)
                        stellarArm = std::min(1.f, .75f * stellarArm + .65f * branches);
                    float gas      = std::exp(
                        2.2f * (coarse - .5f) + 1.8f * (medium - .5f) + 1.2f * (fine - .5f)
                        + 0.7f * (superfine - .5f));
                    float complexes
                        = .45f + 1.3f * smooth(.35f, .78f, medium) + 1.1f * smooth(.55f, .85f, fine);
                    float clusterLight = 5.0f * std::pow(smooth(.58f, .88f, clusters), 2.0f);
                    float asymmetry   = 1 + .16f * std::cos(theta + .8f) * smooth(.1f, .6f, radial);
                    float outerRadius = radial * (1 + .05f * std::sin(3 * theta + 2 * coarse));
                    taper *= outerDisk(outerRadius);
                    float dustPhase = phase + .2f + .25f * medium + .18f * (fine - .5f);
                    if (type == GalaxyType::Sc && radial < 2 * start)
                    {
                        // Keep the inner dust winding around the bulge as the stellar arms fade.
                        float innerTurn = std::log(std::max(radial, .55f * start) / start) / std::tan(pitch);
                        dustPhase += 2 * (winding - innerTurn) * (1 - smooth(start, 2 * start, radial));
                    }
                    float dustArms     = std::exp(42 * (std::cos(dustPhase) - 1));
                    float dustBranches = std::exp(24 * (std::cos(branchPhase + .28f) - 1)) * split;
                    float filaments    = std::exp(-45 * std::abs(fine - .5f))
                                         + 0.7f * std::exp(-50 * std::abs(superfine - .5f));
                    float bar = 0;
                    float innerDust = 0;
                    if (barred)
                    {
                        // Inside the turn, follow the bar rather than cutting off the arm lanes.
                        float along = std::abs(px);
                        float crossBar = pz / .078f;
                        bar = std::exp(-.5f * crossBar * crossBar) * (1 - smooth(.65f * start, 1.3f * start, along));
                        // The leading edges of the two half-bars pass on opposite sides of the nucleus.
                        float laneFade = smooth(.025f, .15f, along);
                        float laneOffset = .042f + .024f * laneFade - .014f * smooth(.15f, start, along);
                        float lane = (pz + std::copysign(laneOffset, px) + .02f * (medium - .5f)
                                      + .010f * (fine - .5f)) / (.004f + .002f * laneFade);
                        float knots = smooth(.30f, .70f, .6f * fine + .4f * superfine);
                        innerDust = (.16f + .64f * knots) * std::exp(-.5f * lane * lane) * laneFade;
                    }
                    float disk = std::exp(-radial / diskScale) * asymmetry;
                    old = (disk * (1 + armStart * stellarArm * (.45f + .15f * gas))
                           + 2.1f * bar)
                          * taper;
                    // Short, loosely wound spurs break up the smooth disk between the main arms.
                    float spurPhase = phase + 5 * radial + 1.2f * (medium - .5f);
                    float spurs = (1 - stellarArm) * (1 - branches) * smooth(.2f, .45f, radial)
                                  * std::exp(3 * (std::cos(spurPhase) - 1));
                    // Dust feathers cross the luminous arms and continue into spurs
                    // (La Vigne et al. 2006). Their spacing here is illustrative.
                    float featherPhase = 12 * theta - 18 * radial + 2 * (medium - .5f);
                    float feather = std::sin(featherPhase) + .45f * (fine - .5f);
                    float feathers = std::exp(-60 * feather * feather) * (stellarArm + spurs);
                    float starFormation = arms + (branched ? 1.45f : .85f) * branches + .45f * spurs;
                    float diffuse = .45f + .4f * bar + armStart * (1.5f * stellarArm + .6f * branches);
                    young = disk * taper
                            * (diffuse + armStart * gas * starFormation * (complexes + clusterLight));
                    // Xilouris et al. (1999): h_dust/h_stars ~ 1.4, z_dust/z_stars ~ 0.5.
                    // Interarm clouds can obscure the bulge from within the disk.
                    float clouds = smooth(.52f, .82f, .55f * fine + .45f * superfine);
                    dust = std::exp(-radial / (diskScale * 1.4f))
                           * (4 * std::lerp(innerDust, dustArms, armStart)
                              + armStart * (.12f + 1.8f * clouds * clouds + 2 * dustBranches + 2 * feathers
                                           + 1.6f * filaments * (stellarArm + .5f * branches + spurs)))
                           * std::pow(gas, .8f) * taper;
                    hii = .7f * smooth(.68f, .88f, clusters) * smooth(.45f, .75f, medium);
                }
                voxels[z * dimensions.x() + x] = { old, young, hii, dust };
            }
        }
        double oldSum   = 0;
        double youngSum = 0;
        for (const auto& column : voxels)
        {
            oldSum += column.x() * cell.x() * cell.z();
            youngSum += column.y() * cell.x() * cell.z();
        }
        float oldNormalization   = oldSum > 0 ? static_cast<float>(1 / oldSum) : 0;
        float youngNormalization = youngSum > 0 ? static_cast<float>(1 / youngSum) : 0;
        SersicFit fit = *bulgeFit;
        if (profile.bulgeRadius > 0)
            for (float& width : fit.sigma)
                width *= profile.bulgeRadius / effectiveRadius;
        sigma = fit.sigma;
        coefficients = normalizedCoefficients(fit, spheroidRadius(), bulgeFraction);
        scaleHeights = type == GalaxyType::S0 ? Eigen::Vector3f(.045f, .02f, .012f) :
                                                Eigen::Vector3f(.012f, .0025f, .006f);
        Eigen::Vector3d color = OldStars.cast<double>() * bulgeFraction;
        for (auto& column : voxels)
        {
            float old   = (1 - bulgeFraction) * (1 - youngFraction) * column.x() * oldNormalization;
            float young = (1 - bulgeFraction) * youngFraction * column.y() * youngNormalization;
            float hii   = young * youngFraction * column.z();
            column = Eigen::Vector4f(old, young - hii, hii, dustDepth * column.w());
            color += (OldStars * old + YoungStars * (young - hii) + HIIRegions * hii).cast<double>()
                     * static_cast<double>(cell.x() * cell.z());
        }
        meanColor = color.cast<float>();
        dusty     = dustDepth > 0;
        return;
    }
    buildIrregular(profile.irregularPattern);
}

Eigen::Vector4f
GalaxyLightModel::sample(const Eigen::Vector3f &p) const
{
    if (separableDisk)
    {
        if ((p.cwiseAbs().array() > halfExtent.array()).any())
            return Eigen::Vector4f::Zero();
        Eigen::Vector2f texel(
            (p.x() / halfExtent.x() + 1) * .5f * dimensions.x() - .5f,
            (p.z() / halfExtent.z() + 1) * .5f * dimensions.z() - .5f);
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
            float u     = std::abs(p.y()) / (2.0f * height);
            float e     = std::exp(-2.0f * u);
            float sech2 = 4.0f * e / ((1.0f + e) * (1.0f + e));
            float norm  = 4.0f * height * std::tanh(std::min(halfExtent.y() / (2.0f * height), 20.0f));
            return sech2 / std::max(norm, 1.0e-6f);
        };
        float bulge = spheroidDensity(p.squaredNorm());
        Eigen::Vector4f result;
        result.head<3>() = OldStars * (column.x() * vertical(scaleHeights.x()) + bulge)
                           + YoungStars * column.y() * vertical(scaleHeights.y())
                           + HIIRegions * column.z() * vertical(scaleHeights.y());
        result.w() = column.w() * vertical(scaleHeights.z());
        return result;
    }
    if (analytic)
    {
        Eigen::Vector4f result;
        result << OldStars * spheroidDensity(p.squaredNorm()), 0;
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

float
GalaxyLightModel::spheroidIntegral(const Eigen::Vector3f &origin, const Eigen::Vector3f &direction,
                                   double start, double end) const
{
    double a = direction.squaredNorm();
    double offset = origin.dot(direction) / a;
    double transverse = origin.cross(direction).squaredNorm() / a;
    double chordSquared = spheroidRadius() * spheroidRadius() - transverse;
    if (chordSquared <= 0)
        return 0;
    double halfChord = std::sqrt(chordSquared / a);
    start = std::max(start + offset, -halfChord);
    end = std::min(end + offset, halfChord);
    if (start >= end)
        return 0;
    double light = 0;
    for (std::size_t i = 0; i < sigma.size(); ++i)
    {
        double s = sigma[i];
        double scale = std::sqrt(a / 2) / s;
        light += coefficients[i] * std::exp(-.5 * transverse / (s * s)) * s
                 * (std::erf(end * scale) - std::erf(start * scale));
    }
    return static_cast<float>(light * std::sqrt(std::numbers::pi / (2 * a)));
}

Eigen::Vector3f
GalaxyLightModel::integrate(
    const Eigen::Vector3f &origin,
    const Eigen::Vector3f &direction,
    int                    maxSteps) const
{
    if (analytic)
        return OldStars * spheroidIntegral(origin, direction, 0, 1e30);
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
        Eigen::Vector3f p = origin + direction * distance;
        Eigen::Vector4f voxel = sample(p);
        if (separableDisk && ds > sigma.front() && p.norm() < .12f + ds)
        {
            float bulge = spheroidIntegral(origin, direction, distance - ds * .5f, distance + ds * .5f);
            voxel.head<3>() += OldStars * (bulge / ds - spheroidDensity(p.squaredNorm()));
        }
        Eigen::Vector3f tau   = Extinction * (voxel.w() * ds);
        light += voxel.head<3>().cwiseProduct(transmission).cwiseProduct(segmentWeight(tau)) * ds;
        transmission = transmission.cwiseProduct((-tau.array()).exp().matrix());
    }
    return light;
}

float
GalaxyLightModel::spheroidDensity(float radiusSquared) const
{
    if ((!analytic && !separableDisk) || radiusSquared >= spheroidRadius() * spheroidRadius())
        return 0;
    float density = 0;
    for (std::size_t i = 0; i < sigma.size(); ++i)
        density += coefficients[i] * std::exp(-.5f * radiusSquared / (sigma[i] * sigma[i]));
    return density;
}

Eigen::Vector3f
GalaxyLightModel::projectedLight(const Eigen::Vector3f &direction, int samples) const
{
    if (analytic)
        return meanColor;

    Eigen::Vector3f view     = direction.normalized();
    Eigen::Vector3f u        = view.unitOrthogonal();
    Eigen::Vector3f v        = view.cross(u);
    Eigen::Vector3d total    = Eigen::Vector3d::Zero();
    float           width    = std::min(halfExtent.x(), u.cwiseAbs().dot(halfExtent));
    float           height   = std::min(halfExtent.x(), v.cwiseAbs().dot(halfExtent));
    // For compact bulges resolve the nucleus in both projected axes, not
    // just the disk thickness. Keep the outer disk sampled as well.
    bool compactBulge = separableDisk && bulgeFraction > 0 && sigma.front() < .002f;
    bool compactDisk = separableDisk && diskScale < .16f;
    if (compactBulge)
        samples = std::max(samples, 32);
    else if (compactDisk)
        samples = std::max(samples, 24);
    int             columns  = samples * (separableDisk && std::abs(u.y()) > .8f ? 2 : 1);
    int             rows     = samples * (separableDisk && std::abs(v.y()) > .8f ? 2 : 1);
    auto            interval = [&](int i, int count, float extent, bool warped)
    {
        float a = -1 + 2.0f * i / count;
        float b = -1 + 2.0f * (i + 1) / count;
        if (warped || compactBulge || compactDisk)
        {
            float scale = compactBulge ? 4 * sigma.front() : scaleHeights.x() + .3f * std::abs(view.y());
            if (compactDisk)
                scale = std::min(scale, diskScale);
            float limit = std::asinh(extent / scale);
            return std::pair{ scale * std::sinh(a * limit), scale * std::sinh(b * limit) };
        }
        return std::pair{ extent * a, extent * b };
    };
    for (int y = 0; y < rows; ++y)
    {
        auto [bottom, top] = interval(y, rows, height, separableDisk && std::abs(v.y()) > .8f);
        for (int x = 0; x < columns; ++x)
        {
            auto [left, right]
                = interval(x, columns, width, separableDisk && std::abs(u.y()) > .8f);
            float cx   = (left + right) * .5f;
            float cy   = (bottom + top) * .5f;
            bool  near = separableDisk && bulgeFraction > 0 && std::abs(cx) < .14f
                        && std::abs(cy) < .14f;
            int   subX    = (near && (right - left) > .04f) ? 4 : 1;
            int   subY    = (near && (top - bottom) > .04f) ? 4 : 1;
            float dx      = (right - left) / static_cast<float>(subX);
            float dy      = (top - bottom) / static_cast<float>(subY);
            int   maxStep = std::min(samples * 2, 128);
            for (int sy = 0; sy < subY; ++sy)
            {
                for (int sx = 0; sx < subX; ++sx)
                {
                    Eigen::Vector3f origin = u * (left + (sx + .5f) * dx)
                                             + v * (bottom + (sy + .5f) * dy) + 2 * view;
                    total += integrate(origin, -view, maxStep).cast<double>()
                             * static_cast<double>(dx * dy);
                }
            }
        }
    }
    return total.cast<float>();
}

GalaxyPhotometry
GalaxyLightModel::buildPhotometry() const
{
    GalaxyPhotometry table;
    for (int y = 0; y < GalaxyInclinationSamples; ++y)
    {
        auto* row = table.samples + y * GalaxyAzimuthSamples;
        for (int x = 0; x < GalaxyAzimuthSamples; ++x)
        {
            Eigen::Map<Eigen::Vector3f> sample(row[x]);
            if (!dusty)
                sample = meanColor;
            else if (y == GalaxyInclinationSamples - 1 && x > 0)
                sample = Eigen::Map<const Eigen::Vector3f>(row[0]);
            else
                sample = projectedLight(galaxySampleDirection(x, y), 16);
        }
    }
    return table;
}

} // namespace celestia::engine
