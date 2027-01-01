// pointstarrenderer.cpp
//
// Copyright (C) 2001-2019, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "pointstarrenderer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include <celastro/astro.h>
#include <celengine/starcolors.h>
#include <celengine/star.h>
#include <celengine/univcoord.h>
#include "observer.h"
#include "pointstarvertexbuffer.h"
#include "psfstarvertexbuffer.h"
#include "render.h"

#include <fmt/printf.h>

using namespace std;
using namespace Eigen;

namespace astro = celestia::astro;
namespace util = celestia::util;
namespace render = celestia::render;
using render::PsfStarVertexBuffer;
using render::psfGreenNormalization;

namespace
{

float smoothStep(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

celestia::engine::detail::LegacyPointAppearance
celestia::engine::detail::legacyPointAppearance(float irradiance, float size, bool scaledDiscs,
                                                float logExposure, float responseScale, float bias)
{
    LegacyPointAppearance result{ size, 0.0f, 0.0f, 0.0f };
    result.alpha = std::max(0.0f, (std::log(irradiance) + logExposure) * responseScale + bias);
    if (result.alpha > 1.0f)
    {
        float logExcess = (result.alpha - 1.0f) / responseScale;
        if (scaledDiscs)
        {
            float discScale = std::min(MaxScaledDiscStarSize, std::exp2(0.3f * astro::LN_MAG * logExcess));
            result.discSize *= std::max(1.0f, discScale);
            result.glareAlpha = std::min(0.5f, discScale / 4.0f);
            result.glareSize = result.discSize * 3.0f;
        }
        else
        {
            float discScale = std::min(100.0f, astro::LN_MAG * logExcess + 2.0f);
            result.glareAlpha = std::min(GlareOpacity, (discScale - 2.0f) / 4.0f);
            result.glareSize = 2.0f * discScale * size;
        }
        result.alpha = 1.0f;
    }
    return result;
}

float
celestia::engine::detail::psfSoftClip(float brightness, float threshold)
{
    if (brightness <= threshold)
        return 0.0f;

    double value = brightness;
    double gate = threshold;
    return static_cast<float>(std::sqrt((value - gate) * (value + gate)));
}

float
celestia::engine::detail::psfPeakRadianceScale(float pointRadius, float exposure, float atmosphereBrightness)
{
    // The integral of max(1 - distance / radius, 0) is pi * radius^2 / 3.
    return exposure * atmosphereBrightness * 3.0f / (std::numbers::pi_v<float> * pointRadius * pointRadius);
}

float
celestia::engine::detail::psfMinimumIrradiance(float peakRadianceScale, float dimGate)
{
    return peakRadianceScale > 0.0f ? dimGate / peakRadianceScale : std::numeric_limits<float>::infinity();
}

float
celestia::engine::detail::psfAtmosphereBrightness(
    float faintestMagnitude,
    float faintestMagnitudeWithoutAtmosphere)
{
    return std::min(1.0f,
                    astro::magToIrradiance(faintestMagnitudeWithoutAtmosphere
                                           - faintestMagnitude));
}

float
celestia::engine::detail::psfGlowOnset(float peakRadiance)
{
    return smoothStep(peakRadiance - 1.0f);
}

float
celestia::engine::detail::psfReflectiveGlowOnset(float glowPeak, float linkedGlowPeak)
{
    return linkedGlowPeak > 0.0f ? psfGlowOnset(glowPeak / linkedGlowPeak) : 1.0f;
}

float
celestia::engine::detail::psfPointFade(float discRadiusPixels,
                                     float pointRadius,
                                     float pointScale)
{
    // Keep at least one pixel of transition even for the smallest cones.
    float fadeEnd = std::max(2.0f, pointRadius * pointScale);
    return smoothStep((fadeEnd - discRadiusPixels) / (fadeEnd - 1.0f));
}

float
celestia::engine::detail::psfStellarGlowFade(float radius, float distance, float depth, float pixelSize)
{
    constexpr float start = 2.0f;
    constexpr float end = 8.0f;
    // The mesh starts drawing at one nominal pixel, even off axis.
    float nominalPixels = radius / (distance * pixelSize);
    float meshHandoff = std::clamp(start - nominalPixels, 0.0f, 1.0f);
    if (depth <= radius || meshHandoff == 1.0f)
        return smoothStep(meshHandoff);
    // Semi-major axis of a sphere's perspective silhouette, in physical pixels.
    float rd = radius / depth;
    float ratio = radius / distance;
    float discRadiusPixels = (rd / pixelSize) * (distance / depth) *
                             std::sqrt(1.0f - ratio * ratio) / (1.0f - rd * rd);
    return smoothStep(std::max(meshHandoff, (end - discRadiusPixels) / (end - start)));
}

celestia::engine::detail::SurfacePsfWeights
celestia::engine::detail::surfacePsfWeights(float projectedRadius, float meshRadius, float shadowOverlap)
{
    // A stretched limb can span many pixels before the native mesh is drawn.
    float meshReady = smoothStep(meshRadius - 1.0f);
    float resolved = smoothStep((projectedRadius - 0.25f) / 0.5f);
    constexpr float end = 18.0f;
    float remaining = smoothStep((end - projectedRadius) / 10.0f);
    // Hand grazing shadows to the native renderer over a quarter radius.
    float shadow = meshReady * smoothStep(4.0f * shadowOverlap);
    float filtered = resolved * std::lerp(1.0f, remaining * remaining * remaining, meshReady) * (1.0f - shadow);
    // Release the normalized point's excess flux linearly with disc area.
    // Even the darkest nonblack 8-bit grey gains more mesh light than this loses.
    float area = projectedRadius * projectedRadius;
    float pointFlux = resolved * (1.0f - shadow) * std::clamp((end * end - area) / (end * end - 1.0f), 0.0f, 1.0f)
                      / std::max(1.0f, area);
    return { 1.0f - resolved, filtered, resolved - filtered, pointFlux, meshReady };
}

float
celestia::engine::detail::psfStellarVisualFade(float pointFade, float discRadiusPixels,
                                              float pointRadius, float pointScale,
                                              float peakRadiance)
{
    constexpr float MaxHalfFloat = 65504.0f;
    if (peakRadiance <= MaxHalfFloat)
        return pointFade;

    // Saturated samples stay bright until the cone disappears. Keep the excess
    // until the disc covers even the far corners of the cone's edge pixels.
    constexpr float HalfPixelDiagonal = std::numbers::sqrt2_v<float> * 0.5f;
    float coverage = psfPointFade(discRadiusPixels, pointRadius + HalfPixelDiagonal / pointScale, pointScale);
    return std::lerp(pointFade, coverage, 1.0f - MaxHalfFloat / peakRadiance);
}

celestia::engine::detail::PsfPeaks
celestia::engine::detail::psfPeakRadiances(float irradiance, float minimumIrradiance, float peakScale, bool meter)
{
    return { peakScale * psfSoftClip(irradiance, minimumIrradiance), meter ? peakScale * irradiance : 0.0f };
}

// Replace the catalog offset only for nearby stars or resolved orbits.
bool celestia::engine::detail::resolveStarPosition(const Star& star, const Observer& observer,
                                                  float pixelSize, float systemLimit,
                                                  float& distance, Vector3f& relativeLy)
{
    const float radius = star.getOrbitalRadius();
    if (distance >= systemLimit && (radius <= 0.0f || radius / (distance * pixelSize) <= 1.0f))
        return false;

    const Vector3d offset = observer.getPosition().offsetFromKm(star.getPosition(observer.getTime()));
    relativeLy = offset.cast<float>() * -astro::kilometersToLightYears(1.0f);
    distance = relativeLy.norm();
    return true;
}

PointStarRenderer::PointStarRenderer() :
    ObjectRenderer(StarDistanceLimit)
{
}

void PointStarRenderer::process(const Star& star, float distance, float irradiance) // NOSONAR(cpp:S3776)
{
    if (distance > distanceLimit)
        return;

    Vector3f starPos = star.getPosition();

    // Calculate the difference at double precision *before* converting to float.
    // This is very important for stars that are far from the origin.
    Vector3f relPos = (starPos.cast<double>() - obsPos).cast<float>();
    bool     hasOrbit = star.getOrbitalRadius() > 0.0f;

    // A very rough check to see if the star may be visible: is the star in
    // front of the viewer? If the star might be close (relPos.x^2 < 0.1) or
    // is moving in an orbit, we'll always regard it as potentially visible.
    // TODO: consider normalizing relPos and comparing relPos*viewNormal against
    // cosFOV--this will cull many more stars than relPos*viewNormal, at the
    // cost of a normalize per star.
    if (relPos.dot(viewNormal) > 0.0f || relPos.x() * relPos.x() < 0.1f || hasOrbit)
    {
        float discSizeInPixels = 0.0f;

        // Special handling for stars less than one light year away . . .
        // We can't just go ahead and render a nearby star in the usual way
        // for two reasons:
        //   * It may be clipped by the near plane
        //   * It may be large enough that we should render it as a mesh
        //     instead of a particle
        // It's possible that the second condition might apply for stars
        // further than a solar system size if the star is huge, the fov is
        // very small and the resolution is high.  We'll ignore this for now
        // and use the most inexpensive test possible . . .
        if (celestia::engine::detail::resolveStarPosition(star, *observer, pixelSize, SolarSystemMaxDistance,
                                                         distance, relPos))
        {
            // Recompute irradiance, including extinction, at the precise distance.
            irradiance = star.getApparentIrradiance(distance);

            discSizeInPixels = star.getRadius() / astro::lightYearsToKilometers(distance) / pixelSize;
        }

        // Stars closer than the maximum solar system size are actually
        // added to the render list and depth sorted, since they may occlude
        // planets.
        if (distance > SolarSystemMaxDistance)
        {
            if (starStyle == StarStyle::PointSpreadFunction)
            {
                // Relative linear-RGB PSF renderer. The shader receives a
                // per-vertex peak using psfPeakRadianceScale's normalization
                // of Vega-normalized irradiance over logical-pixel area.
                // Per-frame constants (psf.peakRadScale,
                // psf.minimumIrradiance, psf.glowA, psf.glowPeakLargeThreshold) are
                // precomputed in renderPointStars so the inner loop only
                // does the per-star dimming and green normalisation.

                const bool meter = renderer->isMeteringScene() && irradiance >= psf.minimumMeterIrradiance;
                const auto peaks = celestia::engine::detail::psfPeakRadiances(
                    irradiance, psf.minimumIrradiance, psf.peakRadScale, meter);
                if (peaks.visual <= 0.0f && peaks.meter <= 0.0f)
                    return;

                const auto& [linearStarColor, greenScale] = colorTemp->lookupPsfColor(star.getTemperature());
                float peakRadCol = peaks.visual * greenScale;

                // Point (cone) contribution
                psf.pointBuffer->addStar(relPos, linearStarColor, Eigen::Vector2f(peakRadCol, peaks.meter * greenScale),
                                         0.0f, 1.0f);

                // Glow (eye-PSF) contribution, additive on top of the point cone
                if (peakRadCol > 1.0f && psf.optimization > 0.0f)
                {
                    float alpha = celestia::engine::detail::psfGlowOnset(peakRadCol);

                    // Soft-clip very bright stars so the eye-PSF radius
                    // stays bounded.  Without this, a single bright star
                    // (or a high faintest-magnitude setting) produces a
                    // runaway bloom that washes out the whole frame.
                    float glowPeak = peakRadCol;
                    if (psf.maxIrradiance > 0.0f)
                    {
                        glowPeak = (1.0f - 1.0f / (peakRadCol / psf.maxIrradiance + 1.0f))
                                   * psf.maxIrradiance;
                    }

                    // Oversize glows go to the batched billboard renderer;
                    // everything smaller stays on the point-sprite path.
                    if (glowPeak > psf.glowPeakLargeThreshold)
                    {
                        psf.glowLargeRenderer->addStar(relPos, linearStarColor, glowPeak, 0.0f, alpha);
                    }
                    else
                    {
                        psf.glowBuffer->addStar(relPos, linearStarColor, glowPeak, 0.0f, alpha);
                    }
                }

                // Meter-only stars must not gain labels that manual exposure suppresses.
                if (peakRadCol <= 0.0f)
                    return;
            }
            else
            {
                Color starColor = colorTemp->lookupColor(star.getTemperature());
                auto appearance = celestia::engine::detail::legacyPointAppearance(
                    irradiance,
                    legacyBaseDiscSize,
                    starStyle == StarStyle::ScaledDiscStars,
                    legacyLogExposure,
                    legacyResponseScale,
                    legacyBrightnessBias);

                if (appearance.glareSize != 0.0f)
                    glareVertexBuffer->addStar(relPos, Color(starColor, appearance.glareAlpha), appearance.glareSize);
                if (appearance.discSize != 0.0f)
                    starVertexBuffer->addStar(relPos, Color(starColor, appearance.alpha), appearance.discSize);
            }

            // Place labels for stars brighter than the specified label threshold brightness
            if (util::is_set(labelMode, RenderLabels::StarLabels) && irradiance > labelThresholdIrradiance)
            {
                Vector3f starDir = relPos.normalized();
                if (starDir.dot(viewNormal) > cosFOV)
                {
                    float distr = min(1.0f, labelResponseScale * std::log(irradiance / labelThresholdIrradiance));
                    Color color = Color(renderer->colors.StarLabel, distr * renderer->colors.StarLabel.alpha());
                    renderer->addBackgroundAnnotation(nullptr,
                                                      starDB->getStarName(star, true),
                                                      color,
                                                      relPos);
                }
            }
        }
        else
        {
            Matrix3f viewMat = renderer->getCameraOrientationf().toRotationMatrix();
            Vector3f viewMatZ = viewMat.row(2);

            RenderListEntry rle;
            rle.renderableType = RenderListEntry::RenderableStar;
            rle.star = &star;

            // Objects in the render list are always rendered relative to
            // a viewer at the origin--this is different than for distant
            // stars.
            float scale = astro::lightYearsToKilometers(1.0f);
            rle.position = relPos * scale;
            rle.centerZ = rle.position.dot(viewMatZ);
            rle.distance = rle.position.norm();
            rle.radius = star.getRadius();
            rle.discSizeInPixels = discSizeInPixels;
            rle.irradiance = irradiance;
            rle.isOpaque = true;
            renderList->push_back(rle);

            if (util::is_set(labelMode, RenderLabels::StarLabels))
            {
                // Position the label slightly in front of the object along a line from
                // object center to viewer.
                Vector3f pos = rle.position;
                pos = pos * (1.0f - star.getRadius() * 1.01f / pos.norm());

                renderer->addSortedAnnotation(nullptr,
                                              starDB->getStarName(star, true),
                                              renderer->colors.StarLabel,
                                              pos);
            }
        }
    }
}
