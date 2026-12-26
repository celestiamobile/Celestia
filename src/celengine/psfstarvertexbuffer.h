// psfstarvertexbuffer.h
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <Eigen/Core>

#include <celutil/classops.h>
#include "starbatch.h"

class Color;
class Renderer;
class CelestiaGLProgram;

namespace celestia::render
{

struct alignas(16) PsfStarParams
{
    static constexpr unsigned int Slot = 0;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView;
    Matrix projection;
    Matrix mvp;
    float invWidth, invHeight, pointRadius, pointScale;
    float a, b, minVisRad, meterScale;
    float glow, fisheye, padding[2]{};

    bool operator==(const PsfStarParams&) const = default;
};

static_assert(sizeof(PsfStarParams) == 240);

// Vertex buffer used by StarStyle::PointSpreadFunction.
// Vertices carry per-star peak radiance (HDR float) and a linear, green-
// normalised colour.  Oversized center cones use an instanced billboard
// fallback selected by start() from the configured radius and DPI scale.
class PsfStarVertexBuffer : public StarPipelineFlushable, private util::NoMove
{
public:
    using capacity_t = unsigned int;

    enum class Mode
    {
        Point = 0,
        Glow  = 1,
        LargeGlow,
    };

    PsfStarVertexBuffer(Renderer &renderer, capacity_t capacity);
    ~PsfStarVertexBuffer() override;
    PsfStarVertexBuffer() = delete;

    void start(Mode mode);
    void render();
    void finish() override;

    void addStar(const Eigen::Vector3f &pos, const Color &color, float peakRadiance,
                 float limbRadius = 0.0f, float alpha = 1.0f);
    void addStar(const Eigen::Vector3f &pos, const Color &color, const Eigen::Vector2f &radiance,
                 float limbRadius, float alpha);

    void setPointRadius(float r)      { m_pointRadius = r; }
    void setOptimization(float opt)   { m_optimization = opt; }
    void setPointScale(float scale)   { m_pointScale = scale; }

private:
    struct StarVertex
    {
        Eigen::Vector3f        position;
        Eigen::Vector2f        radiance;     // visual and unclipped metering peaks
        float                  limbRadius;   // resolved-body limb (px), 0 if none
        float                  alpha;        // glow fade, full float precision
        std::array<std::uint8_t, 4> color; // rgb only; alpha byte unused
    };

    Renderer                       &m_renderer;
    capacity_t                      m_capacity;
    capacity_t                      m_nStars                { 0 };
    std::unique_ptr<StarVertex[]>   m_vertices; //NOSONAR
    Mode                            m_mode                  { Mode::Point };
    float                           m_pointRadius           { 1.5f };
    float                           m_optimization          { 0.1f };
    float                           m_pointScale            { 1.0f };
    CelestiaGLProgram              *m_prog                  { nullptr };
    StarBatch<PsfStarParams> m_batch;
};

// Normalises linear RGB using green as a V-band proxy, following CSR.py.
// Desaturates toward `saturationLimit` and returns a max-channel-normalized tint.
// Multiply peak radiance by `greenScale` to recover green normalization.
// Reference surface emission instead preserves authored RGB and peak-channel flux.
Color psfGreenNormalization(const Color &c, float saturationLimit, float &greenScale,
                            bool referenceEmission);

} // namespace celestia::render
