// pointstarvertexbuffer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cassert>
#include <memory>
#include <Eigen/Core>

#include <celutil/classops.h>
#include <celutil/color.h>
#include "starbatch.h"

struct alignas(16) StarParams
{
    static constexpr unsigned int Slot = 1;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView;
    Matrix projection;
    Matrix mvp;
    float invWidth, invHeight, pointScale, fisheye;
    float exposure, meterScale, distant, padding{};

    bool operator==(const StarParams&) const = default;
};

static_assert(sizeof(StarParams) == 224);

// Legacy stars and glare, drawn as native points or instanced billboards.
class PointStarVertexBuffer : public celestia::render::StarPipelineFlushable,
                              private celestia::util::NoMove
{
public:
    using capacity_t = unsigned int;

    PointStarVertexBuffer(Renderer &renderer, capacity_t capacity);
    ~PointStarVertexBuffer() override = default;
    PointStarVertexBuffer() = delete;

    void start(bool billboard, float pointScale = 0.0f);
    void render();
    void finish() override;
    void addStar(const Eigen::Vector3f &pos, const Color &color, float size);
    void setTexture(Texture&, const celestia::gpu::SamplerState*);

private:
    struct StarVertex
    {
        Eigen::Vector3f position;
        float size;
        unsigned char color[4];
    };

    Renderer                       &m_renderer;
    capacity_t                      m_capacity;
    capacity_t                      m_nStars                { 0 };
    std::unique_ptr<StarVertex[]>   m_vertices;
    const celestia::gpu::SampledTexture* m_texture{};
    const celestia::gpu::SamplerState* m_sampler{};
    float                           m_pointScale{};
    CelestiaGLProgram              *m_prog                  { nullptr };

    celestia::render::StarBatch<StarParams> m_batch;
};

inline void
PointStarVertexBuffer::addStar(const Eigen::Vector3f &pos,
                               const Color &color,
                               float size)
{
    assert(m_nStars < m_capacity);

    m_vertices[m_nStars].position = pos;
    m_vertices[m_nStars].size = size;
    color.get(m_vertices[m_nStars].color);
    ++m_nStars;

    if (m_nStars == m_capacity)
        render();
}
