// globulardata.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "globulardata.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

#include <celmath/randutils.h>
#include <celutil/color.h>

namespace celestia::render
{

float
globularRelativeStarDensity(float eta, float rRatio)
{
    constexpr float RRatio_min = 50.11872336272722f; // 10 ** 1.7

    /*! As alpha blending weight (relStarDensity) I take the theoretical
     *  number of globular stars in 2d projection at a distance
     *  rho = r / r_c = eta * r_t from the center (cf. King_1962's Eq.(18)),
     *  divided by the area = PI * rho * rho . This number density of stars
     *  I normalized to 1 at rho=0.

     *  The resulting blending weight increases strongly -> 1 if the
     *  2d number density of stars rises, i.e for rho -> 0.

     *  Since the central "cloud" is due to lack of visual resolution,
     *  rather than cluster morphology, we limit it's size by
     *  taking max(C_ref, CBin). Smaller c gives a shallower distribution!
     */

    rRatio = std::max(RRatio_min, rRatio);
    float Xi = 1.0f / std::sqrt(1.0f + rRatio * rRatio);
    float XI2 = Xi * Xi;
    float rho2 = 1.0001f + eta * eta * rRatio * rRatio; //add 1e-4 as regulator near rho=0

    return ((std::log(rho2) + 4.0f * (1.0f - std::sqrt(rho2)) * Xi) / (rho2 - 1.0f) + XI2) / (1.0f - 2.0f * Xi + XI2);
}

void
globularCenterTextureEval(float u, float v, float RRatio, std::byte *pixel)
{
    /*! For reasons of speed, calculate central "cloud" texture only for
     *  8 bins of King_1962 concentration, c = CBin, XI(CBin), RRatio(CBin).
     */

    // Skyplane projected King_1962 profile at center (rho = eta = 0):
    float c2d = 1.0f - 1.0f / std::sqrt(1.0f + RRatio * RRatio);

    // eta^2 = u * u  + v * v = 1 is the biggest circle fitting into the quadratic
    // procedural texture. Hence clipping
    float eta = std::min(1.0f, std::hypot(u, v));  // u,v = (-1..1)

    // eta = 1 corresponds to tidalRadius:

    float rho   = eta  * RRatio;
    float rho2  = 1.0f + rho * rho;

    // Skyplane projected King_1962 profile (Eq.(14)), vanishes for eta = 1:
    // i.e. absolutely no globular stars for r > tidalRadius:

    float profile_2d = (1.0f / std::sqrt(rho2) - 1.0f)/c2d + 1.0f;
    profile_2d = profile_2d * profile_2d;

    *pixel = static_cast<std::byte>(globularRelativeStarDensity(eta, RRatio) * profile_2d * 255.99f);
}

void
globularColorTextureEval(float u, float /*v*/, std::byte *pixel)
{
    auto i = static_cast<int>((u * 0.5f + 0.5f) * 255.99f); // [-1, 1] -> [0, 255]

    // Build RGB color table, using hue, saturation, value as input.
    // Hue in degrees.

    // Location of hue transition and saturation peak in color index space:
    constexpr int i0 = 36;
    constexpr int i_satmax = 16;
    // Width of hue transition in color index space:
    constexpr float i_width = 3.0f;

    constexpr float sat_l = 0.08f;
    constexpr float sat_h = 0.1f;
    constexpr float hue_r = 27.0f;
    constexpr float hue_b = 220.0f;

    if (i == 255)
    {
        // Red Giant star color: i = 255:
        Color::fromHSV(25.0f, 0.65f, 1.0f).get(std::span<std::byte, 4>{pixel, 4});
    }
    else
    {
        // normal stars: i < 255, generic color profile for now, improve later
        // simple qualitative saturation profile:
        // i_satmax is value of i where sat = sat_h + sat_l maximal

        float x = static_cast<float>(i) / static_cast<float>(i_satmax);
        float sat = sat_l + 2 * sat_h /(x + 1.0f / x);

        // Fast transition from hue_r to hue_b at i = i0 within a width
        // i_width in color index space:

        float hue = hue_r + 0.5f * (hue_b - hue_r) * (std::tanh(static_cast<float>(i - i0) / i_width) + 1.0f);

        // Prevent green stars
        if (hue > 60.0 && hue < 180.0)
            sat = 0.0f;

        Color::fromHSV(hue, sat, 0.85f).get(std::span<std::byte, 4>{pixel, 4});
    }
}

void
buildGlobularForm(GlobularFormData& globularForm, float c)
{
    std::vector<GlobularBlob> globularPoints;

    float rRatio = std::pow(10.0f, c); //  = r_t / r_c
    float cc = 1.0f + rRatio * rRatio;
    unsigned int i = 0;

    // Value of King_1962 luminosity profile at center:

    float prob0 = std::sqrt(cc) - 1.0f;

    /*! Generate the globular star distribution randomly, according
     *  to the  King_1962 surface density profile f(r), eq.(14).
     *
     *  rho = r / r_c = eta r_t / r_c, 0 <= eta <= 1,
     *  coreRadius r_c, tidalRadius r_t, King concentration c = log10(r_t/r_c).
     */

    auto& rng = math::getRNG();
    rng.seed(1312);
    while (i < 8192u)
    {
        /*!
         *  Use a combination of the Inverse Transform method and
         *  Von Neumann's Acceptance-Rejection method for generating sprite stars
         *  with eta distributed according to the exact King luminosity profile.
         *
         * This algorithm leads to almost 100% efficiency for all values of
         * parameters and variables!
         */

        float uu = math::RealDists<float>::Unit(rng);

        /* First step: eta distributed as inverse power distribution (~1/Z^2)
         * that majorizes the exact King profile. Compute eta in terms of uniformly
         * distributed variable uu! Normalization to 1 for eta -> 0.
         */

        float eta = std::tan(uu * std::atan(rRatio)) / rRatio;

        float rho = eta * rRatio;
        float  cH = 1.0f/(1.0f + rho * rho);
        float   Z = std::sqrt((1.0f + rho * rho)/cc); // scaling variable

        // Express King_1962 profile in terms of the UNIVERSAL variable 0 < Z <= 1,

        float prob = (1.0f - 1.0f / Z) / prob0;
        prob = prob * prob;

        /* Second step: Use Acceptance-Rejection method (Von Neumann) for
         * correcting the power distribution of eta into the exact,
         * desired King form 'prob'!
         */

        if (math::RealDists<float>::Unit(rng) >= prob / cH)
            continue;

        /* Generate 3d points of globular cluster stars in polar coordinates:
            * Distribution in eta (<=> r) according to King's profile.
            * Uniform distribution on any spherical surface for given eta.
            * Note: u = cos(phi) must be used as a stochastic variable to get uniformity in angle!
            */
        float u = math::RealDists<float>::SignedUnit(rng);
        float theta = math::RealDists<float>::SignedFullAngle(rng);
        float sthetu2 = std::sin(theta) * std::sqrt(1.0f - u * u);

        // x,y,z points within -0.5..+0.5, as required for consistency:
        GlobularBlob& b = globularPoints.emplace_back();
        b.position = 0.5f * Eigen::Vector3f(eta * std::sqrt(1.0f - u * u) * std::cos(theta),
                                            eta * sthetu2,
                                            eta * u);

        /*
            * Note: 2d projection in x-z plane, according to Celestia's
            * conventions! Hence...
            */
        b.radius_2d = eta * std::sqrt(1.0f - sthetu2 * sthetu2);

        /* For now, implement only a generic spectrum for normal cluster
            * stars, modelled from Hubble photo of M80.
            * Blue Stragglers are qualitatively accounted for...
            * assume color index poportional to Z as function of which the King profile
            * becomes universal!
            */

        b.colorIndex = static_cast<std::uint8_t>(Z * 254);

        ++i;
    }

    globularForm.gblobs = std::move(globularPoints);
}

void
globularStarTextureEval(float u, float v, std::byte *pixel)
{
    // use an exponential luminosity shape for the individual stars
    // giving sort of a halo for the brighter (i.e.bigger) stars.

    static const float Lumi0 = std::exp(-3.0f);
    float lumi = std::max(0.0f, std::exp(-3.0f * std::hypot(u, v)) - Lumi0);

    *pixel = static_cast<std::byte>(lumi * 255.99f);
}

int
globularSpriteCount(const GlobularFormData& form, float detail, float starSize, float minimumFeatureSize)
{
    auto nPoints = static_cast<int>(static_cast<float>(form.gblobs.size()) * std::clamp(detail, 0.0f, 1.0f));

    for (int i = 128; i < nPoints; i<<=1)
    {
        starSize *= GlobularSpriteScale;

        if (starSize < minimumFeatureSize)
            return i;
    }

    return nPoints;
}

} // namespace celestia::render
