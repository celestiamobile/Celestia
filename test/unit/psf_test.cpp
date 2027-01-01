// psf_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <cmath>
#include <limits>

#include <doctest.h>

#include <celastro/astro.h>
#include <celengine/pointstarrenderer.h>

using celestia::engine::detail::psfGlowOnset;
using celestia::engine::detail::psfPointFade;
using celestia::engine::detail::psfReflectiveGlowOnset;

TEST_SUITE_BEGIN("PSF");

TEST_CASE("Reflected light is shared between point, optical surface and mesh without double counting")
{
    using celestia::engine::detail::surfacePsfWeights;
    auto previous = surfacePsfWeights(0.0f, 0.0f);
    CHECK(previous.point == 1.0f);
    float previousFlux = 0.0f;
    for (int i = 1; i <= 200; ++i)
    {
        float radius = 0.1f * i;
        auto weights = surfacePsfWeights(radius, radius);
        CAPTURE(radius);
        CHECK(weights.point <= previous.point);
        CHECK(weights.mesh >= previous.mesh);
        CHECK(weights.filtered >= 0.0f);
        CHECK(weights.point + weights.filtered + weights.mesh == doctest::Approx(1.0f));
        if (radius < 1.0f)
            CHECK(weights.mesh == 0.0f);
        else
        {
            constexpr float dark = 1.0f / 255.0f;
            float flux = radius * radius * (dark + (1.0f - dark) * weights.pointFlux);
            CHECK(flux >= previousFlux);
            previousFlux = flux;
        }
        previous = weights;
    }
    CHECK(surfacePsfWeights(4.5f, 4.5f).filtered == 1.0f);
    CHECK(previous.mesh == 1.0f);
}

TEST_CASE("Wide views and grazing eclipses cannot hand light to an absent mesh")
{
    using celestia::engine::detail::surfacePsfWeights;
    CHECK(surfacePsfWeights(20.0f, 0.95f).filtered == 1.0f);
    for (float radius : { 0.6f, 0.95f, 1.5f, 4.0f })
    {
        auto lit = surfacePsfWeights(4.0f, radius);
        auto grazing = surfacePsfWeights(4.0f, radius, 0.01f);
        auto eclipsed = surfacePsfWeights(4.0f, radius, 0.5f);
        CHECK(grazing.filtered > 0.99f);
        CHECK(eclipsed.mesh >= grazing.mesh);
        if (radius < 1.0f)
            CHECK(eclipsed.filtered == lit.filtered);
        else
            CHECK(grazing.filtered < lit.filtered);
        if (radius >= 2.0f)
            CHECK(eclipsed.filtered == 0.0f);
    }
}

TEST_CASE("Saturated stellar cones cover edge pixels until the surface takes over")
{
    auto visualFade = [](float radius, float scale, float peak)
    {
        float fade = psfPointFade(radius, 1.5f, scale);
        return celestia::engine::detail::psfStellarVisualFade(fade, radius, 1.5f, scale, peak);
    };

    for (float scale : { 1.0f, 2.0f, 3.0f })
    {
        float edge = 1.5f * scale;
        CHECK(visualFade(edge, scale, 65504.0f) == psfPointFade(edge, 1.5f, scale));
        CHECK(visualFade(edge, scale, 1.0e9f) > 0.0f);
        CHECK(visualFade(edge + 0.5f, scale, 1.0e9f) > 0.0f);
        CHECK(visualFade(edge + 0.71f, scale, 1.0e9f) == 0.0f);
        CHECK(visualFade(1.0f, scale, 1.0e9f) == 1.0f);
    }
}

TEST_CASE("PSF soft clipping preserves its curve without overflowing finite peaks")
{
    using celestia::engine::detail::psfSoftClip;
    CHECK(psfSoftClip(2.0f, 3.0f) == 0.0f);
    CHECK(psfSoftClip(1.0f, std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(psfSoftClip(5.0f, 3.0f) == doctest::Approx(4.0f));
    for (float peak : { 1.0e20f, 1.0e30f, std::numeric_limits<float>::max() })
    {
        CAPTURE(peak);
        float actual = psfSoftClip(peak, peak * 0.5f);
        double p = peak;
        double g = p * 0.5;
        CHECK(std::isfinite(actual));
        CHECK(actual == doctest::Approx(std::sqrt(p * p - g * g)));
    }
    float gate = 1.0e20f;
    float peak = std::nextafter(gate, std::numeric_limits<float>::infinity());
    double p = peak;
    double g = gate;
    CHECK(psfSoftClip(peak, gate) == doctest::Approx(std::sqrt((p - g) * (p + g))));
}

TEST_CASE("PSF peak radiances preserve unclipped metering flux below the visual gate")
{
    using celestia::engine::detail::psfPeakRadiances;
    auto clipped = psfPeakRadiances(2.0f, 3.0f, 5.0f, true);
    CHECK(clipped.visual == 0.0f);
    CHECK(clipped.meter == doctest::Approx(10.0f));

    auto visible = psfPeakRadiances(5.0f, 3.0f, 2.0f, true);
    CHECK(visible.visual == doctest::Approx(8.0f));
    CHECK(visible.meter == doctest::Approx(10.0f));

    auto displayOnly = psfPeakRadiances(5.0f, 3.0f, 2.0f, false);
    CHECK(displayOnly.visual == visible.visual);
    CHECK(displayOnly.meter == 0.0f);
}

TEST_CASE("PSF glow fades in between peak radiance one and two")
{
    CHECK(psfGlowOnset(0.0f) == 0.0f);
    CHECK(psfGlowOnset(0.5f) == 0.0f);
    CHECK(psfGlowOnset(1.0f) == 0.0f);
    CHECK(psfGlowOnset(1.25f) == doctest::Approx(0.15625f));
    CHECK(psfGlowOnset(1.5f) == doctest::Approx(0.5f));
    CHECK(psfGlowOnset(1.75f) == doctest::Approx(0.84375f));
    CHECK(psfGlowOnset(2.0f) == 1.0f);
    CHECK(psfGlowOnset(100.0f) == 1.0f);
    CHECK(psfGlowOnset(std::numeric_limits<float>::max()) == 1.0f);
}

TEST_CASE("PSF glow onset is continuous at both thresholds")
{
    float aboveOne = psfGlowOnset(std::nextafter(1.0f, 2.0f));
    CHECK(aboveOne > 0.0f);
    CHECK(aboveOne < 1.0e-6f);
    CHECK(psfGlowOnset(std::nextafter(1.0f, 0.0f)) == 0.0f);

    CHECK(psfGlowOnset(std::nextafter(2.0f, 1.0f)) > 1.0f - 1.0e-6f);
    CHECK(psfGlowOnset(std::nextafter(2.0f, 3.0f)) == 1.0f);
}

TEST_CASE("PSF glow onset is bounded and monotonic")
{
    float previous = 0.0f;
    for (int i = 0; i <= 300; ++i)
    {
        float alpha = psfGlowOnset(static_cast<float>(i) / 100.0f);
        CHECK(alpha >= previous);
        CHECK(alpha >= 0.0f);
        CHECK(alpha <= 1.0f);
        previous = alpha;
    }
}

TEST_CASE("PSF point fades out as the disc resolves")
{
    CHECK(psfPointFade(0.0f, 1.5f, 1.0f) == 1.0f);
    CHECK(psfPointFade(0.5f, 1.5f, 1.0f) == 1.0f);
    CHECK(psfPointFade(1.0f, 1.5f, 1.0f) == 1.0f);
    CHECK(psfPointFade(1.25f, 1.5f, 1.0f) == doctest::Approx(0.84375f));
    CHECK(psfPointFade(1.5f, 1.5f, 1.0f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(1.75f, 1.5f, 1.0f) == doctest::Approx(0.15625f));
    CHECK(psfPointFade(2.0f, 1.5f, 1.0f) == 0.0f);
    CHECK(psfPointFade(100.0f, 1.5f, 1.0f) == 0.0f);
}

TEST_CASE("Resolved stellar glow retires independently of the point core")
{
    using celestia::engine::detail::psfStellarGlowFade;
    constexpr float distance = 100000.0f;
    constexpr float pixelSize = 1.0f / distance;
    CHECK(psfStellarGlowFade(0.5f, distance, distance, pixelSize) == 1.0f);
    CHECK(psfStellarGlowFade(2.0f, distance, distance, pixelSize) == 1.0f);
    CHECK(psfPointFade(5.0f, 1.5f, 1.0f) == 0.0f);
    CHECK(psfStellarGlowFade(5.0f, distance, distance, pixelSize) == doctest::Approx(0.5f));
    CHECK(psfStellarGlowFade(8.0f, distance, distance, pixelSize) == 0.0f);
    CHECK(psfStellarGlowFade(5.0f, distance, 0.5f * distance, pixelSize) == 0.0f);
    CHECK(psfStellarGlowFade(0.9f, distance, 0.316f * distance, pixelSize) == 1.0f);
    CHECK(psfStellarGlowFade(1.5f, distance, 0.316f * distance, pixelSize) == doctest::Approx(0.5f));
    CHECK(psfStellarGlowFade(5.0f, distance, 5.0f, pixelSize) == 0.0f);
}

TEST_CASE("PSF reflective glow fades smoothly at the limb overflow threshold")
{
    CHECK(psfReflectiveGlowOnset(10.0f, 0.0f) == 1.0f);
    for (float linkedPeak : { 0.1f, 1.0f, 10.0f, 1000.0f })
    {
        CAPTURE(linkedPeak);
        CHECK(psfReflectiveGlowOnset(0.0f, linkedPeak) == 0.0f);
        CHECK(psfReflectiveGlowOnset(linkedPeak, linkedPeak) == 0.0f);
        CHECK(psfReflectiveGlowOnset(1.5f * linkedPeak, linkedPeak) == doctest::Approx(0.5f));
        CHECK(psfReflectiveGlowOnset(2.0f * linkedPeak, linkedPeak) == 1.0f);
        CHECK(psfReflectiveGlowOnset(10.0f * linkedPeak, linkedPeak) == 1.0f);
        CHECK(psfReflectiveGlowOnset(std::nextafter(linkedPeak, 0.0f), linkedPeak) == 0.0f);
        CHECK(psfReflectiveGlowOnset(std::nextafter(linkedPeak, 2.0f * linkedPeak), linkedPeak) < 1.0e-6f);
        CHECK(psfReflectiveGlowOnset(std::nextafter(2.0f * linkedPeak, linkedPeak), linkedPeak) > 1.0f - 1.0e-6f);

        float previous = 0.0f;
        for (int i = 0; i <= 300; ++i)
        {
            float alpha = psfReflectiveGlowOnset(linkedPeak * (static_cast<float>(i) / 100.0f), linkedPeak);
            CHECK(alpha >= previous);
            CHECK(alpha >= 0.0f);
            CHECK(alpha <= 1.0f);
            previous = alpha;
        }
    }
}

TEST_CASE("PSF point transition follows the DPI-scaled cone radius")
{
    CHECK(psfPointFade(1.5f, 1.0f, 1.0f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(1.5f, 1.0f, 0.5f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(2.0f, 1.5f, 2.0f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(2.0f, 3.0f, 1.0f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(3.0f, 1.5f, 2.0f) == 0.0f);
    CHECK(psfPointFade(10.5f, 10.0f, 2.0f) == doctest::Approx(0.5f));
    CHECK(psfPointFade(20.0f, 10.0f, 2.0f) == 0.0f);
}

TEST_CASE("PSF point fade is continuous and monotonic across radii and DPI scales")
{
    for (float radius : { 1.0f, 1.5f, 10.0f })
    {
        for (float scale : { 0.5f, 1.0f, 2.0f, 4.0f })
        {
            CAPTURE(radius);
            CAPTURE(scale);
            float fadeEnd = std::max(2.0f, radius * scale);
            CHECK(psfPointFade(1.0f, radius, scale) == 1.0f);
            CHECK(psfPointFade(std::nextafter(1.0f, 2.0f), radius, scale) > 1.0f - 1.0e-6f);
            CHECK(psfPointFade(std::nextafter(fadeEnd, 1.0f), radius, scale) < 1.0e-6f);
            CHECK(psfPointFade(fadeEnd, radius, scale) == 0.0f);

            float previous = 1.0f;
            for (int i = 0; i <= 200; ++i)
            {
                float discRadius = static_cast<float>(i) * fadeEnd / 100.0f;
                float fade = psfPointFade(discRadius, radius, scale);
                CHECK(fade <= previous);
                CHECK(fade >= 0.0f);
                CHECK(fade <= 1.0f);
                previous = fade;
            }
        }
    }
}

TEST_SUITE_END();

TEST_SUITE_BEGIN("Legacy point styles");

TEST_CASE("Flux response preserves legacy point size opacity and glare")
{
    namespace astro = celestia::astro;
    using celestia::engine::detail::legacyPointAppearance;
    for (bool scaled : { false, true })
    {
        float scale = 0.1667f * (scaled ? 2.0f : 1.0f);
        float faintest = 8.0f;
        float saturation = faintest - 1.0f / scale;
        for (float magnitude : { -50.0f, -3.0f, 0.0f, 2.0f, 6.0f, 8.0f, 20.0f })
        {
            CAPTURE(scaled);
            CAPTURE(magnitude);
            float alpha = std::max(0.0f, (faintest - magnitude) * scale);
            float size = 5.0f, glareSize = 0.0f, glareAlpha = 0.0f;
            if (alpha > 1.0f)
            {
                if (scaled)
                {
                    float discScale = std::min(MaxScaledDiscStarSize, std::exp2(0.3f * (saturation - magnitude)));
                    size *= std::max(1.0f, discScale);
                    glareSize = size * 3.0f;
                    glareAlpha = std::min(0.5f, discScale / 4.0f);
                }
                else
                {
                    float discScale = std::min(100.0f, saturation - magnitude + 2.0f);
                    glareSize = 10.0f * discScale;
                    glareAlpha = std::min(GlareOpacity, (discScale - 2.0f) / 4.0f);
                }
                alpha = 1.0f;
            }
            auto actual = legacyPointAppearance(astro::magToIrradiance(magnitude), 5.0f, scaled,
                                                faintest / astro::LN_MAG, scale * astro::LN_MAG, 0.0f);
            CHECK(actual.discSize == doctest::Approx(size).epsilon(0.0001));
            CHECK(actual.alpha == doctest::Approx(alpha).epsilon(0.0001));
            CHECK(actual.glareSize == doctest::Approx(glareSize).epsilon(0.0001));
            CHECK(actual.glareAlpha == doctest::Approx(glareAlpha).epsilon(0.0001));
        }
    }
}

TEST_CASE("Legacy flux response handles dark and overflowing sources")
{
    using celestia::engine::detail::legacyPointAppearance;
    for (bool scaled : { false, true })
    {
        auto dark = legacyPointAppearance(0.0f, 5.0f, scaled, 8.0f, 0.2f, 0.0f);
        CHECK(dark.alpha == 0.0f);
        CHECK(dark.glareSize == 0.0f);
        CHECK(dark.glareAlpha == 0.0f);
        auto bright = legacyPointAppearance(std::numeric_limits<float>::infinity(), 5.0f, scaled, 8.0f, 0.2f, 0.0f);
        CHECK(bright.alpha == 1.0f);
        CHECK(std::isfinite(bright.discSize));
        CHECK(std::isfinite(bright.glareSize));
        CHECK(bright.glareAlpha > 0.0f);
    }
}

TEST_SUITE_END();
