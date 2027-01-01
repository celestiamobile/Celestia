// pointstarrenderer.h
//
// Copyright (C) 2001-2019, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <vector>

#include <Eigen/Core>

#include <celutil/color.h>

#include "objectrenderer.h"
#include "renderflags.h"
#include "renderlistentry.h"

class ColorTemperatureTable;
class PointStarVertexBuffer;
namespace celestia::render { class PsfStarVertexBuffer; }
class Star;
class StarDatabase;

// TODO: move these variables to PointStarRenderer class
// without adding a variable. Requires C++17
constexpr inline float StarDistanceLimit     = 1.0e6f;
// Star disc size in pixels
constexpr inline float BaseStarDiscSize      = 5.0f;
constexpr inline float MaxScaledDiscStarSize = 8.0f;
constexpr inline float GlareOpacity          = 0.65f;

namespace celestia::engine::detail
{

bool resolveStarPosition(const Star&, const Observer&, float pixelSize, float systemLimit,
                         float& distance, Eigen::Vector3f& relativeLy);

struct LegacyPointAppearance
{
    float discSize;
    float alpha;
    float glareSize;
    float glareAlpha;
};

LegacyPointAppearance legacyPointAppearance(float irradiance, float size, bool scaledDiscs,
                                            float logExposure, float responseScale, float bias);

float psfSoftClip(float brightness, float threshold);

// Maps Vega-normalized irradiance to cone peak radiance; the integral is
// exposure * atmosphereBrightness over 96-DPI logical-pixel area.
float psfPeakRadianceScale(float pointRadius, float exposure, float atmosphereBrightness);

float psfMinimumIrradiance(float peakRadianceScale, float dimGate);

float psfAtmosphereBrightness(float faintestMagnitude,
                              float faintestMagnitudeWithoutAtmosphere);

// Fade glow in over peak radiance [1, 2], before the glow's soft-clip.
float psfGlowOnset(float peakRadiance);

// Fade reflective glow over [1, 2] times the peak needed to reach the limb.
float psfReflectiveGlowOnset(float glowPeak, float linkedGlowPeak);

// Fade the cone after the mesh resolves, using physical pixels for the disc radius.
float psfPointFade(float discRadiusPixels, float pointRadius, float pointScale);
float psfStellarGlowFade(float radius, float distance, float depth, float pixelSize);

struct SurfacePsfWeights
{
    float point;
    float filtered;
    float mesh;
    float pointFlux;
    float secondary;
};

SurfacePsfWeights surfacePsfWeights(float projectedRadius, float meshRadius, float shadowOverlap = 0.0f);

float psfStellarVisualFade(float pointFade, float discRadiusPixels, float pointRadius,
                          float pointScale, float peakRadiance);

// Visual soft-clipped peak and linear metering peak, before color normalization.
struct PsfPeaks
{
    float visual;
    float meter;
};

PsfPeaks psfPeakRadiances(float irradiance, float minimumIrradiance, float peakScale, bool meter);
} // namespace celestia::engine::detail

class PointStarRenderer : public ObjectRenderer<Star, float>
{
public:
    // PSF-specific configuration and per-frame state, grouped to keep
    // PointStarRenderer's top-level field count manageable.
    struct PsfState
    {
        celestia::render::PsfStarVertexBuffer*  pointBuffer       { nullptr };
        celestia::render::PsfStarVertexBuffer*  glowBuffer        { nullptr };
        celestia::render::PsfStarVertexBuffer* glowLargeRenderer { nullptr };

        // Projection/modelview used by the large-glow fallback for
        // far-star PSF blooms whose gl_PointSize would exceed the
        // driver's maximum.  Same matrices the psf glow buffer flushes
        // against.
        const Eigen::Matrix4f* proj      { nullptr };
        const Eigen::Matrix4f* modelView { nullptr };

        // User-facing parameters (set per-frame from Renderer state).
        float pointRadius    { 1.5f };   // 96-DPI logical pixels
        float pointScale     { 1.0f };   // DPI scale
        float optimization   { 0.1f };
        float maxIrradiance  { 0.0f };   // 0 = disabled
        float exposure       { 1.0f };

        // Per-frame derived constants, hoisted out of process() to keep
        // the per-star inner loop tight.  Filled in renderPointStars
        // before findVisibleStars runs.
        float peakRadScale          { 0.0f }; // psfPeakRadianceScale, before tint and dim clipping
        float minimumIrradiance     { 0.0f }; // source-space soft-clip threshold
        float minimumMeterIrradiance{ 0.0f }; // exposure-independent catalog cutoff
        float glowA                 { 0.0f }; // optimization / r
        float glowPeakLargeThreshold{ 0.0f }; // glowPeak above which sizePhys > maxPointSize
    };

    PointStarRenderer();
    void process(const Star &star, float distance, float irradiance) override;

    Eigen::Vector3d obsPos;
    Eigen::Vector3f viewNormal;
    std::vector<RenderListEntry>* renderList    { nullptr };
    PointStarVertexBuffer* starVertexBuffer     { nullptr };
    PointStarVertexBuffer* glareVertexBuffer    { nullptr };
    const StarDatabase* starDB                  { nullptr };
    const ColorTemperatureTable* colorTemp      { nullptr };
    float SolarSystemMaxDistance                { 1.0f };
    float labelResponseScale                    { 0.0f };
    float cosFOV                                { 1.0f };

    StarStyle starStyle                         { StarStyle::FuzzyPointStars };
    float legacyBaseDiscSize                    { BaseStarDiscSize };
    float legacyLogExposure                     { 0.0f };
    float legacyResponseScale                   { 0.0f };
    float legacyBrightnessBias                  { 0.0f };
    PsfState  psf;
};
