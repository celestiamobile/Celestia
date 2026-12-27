// cometrenderer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <Eigen/Core>

#include "buffer.h"
#include "commandencoder.h"
#include "pipeline.h"
#include "vertexobject.h"

class Body;
class Observer;
class Renderer;
class CelestiaGLProgram;
struct Matrices;

namespace celestia::render
{

struct alignas(16) CometParams
{
    static constexpr unsigned int Slot = 1;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView;
    Matrix projection;
    Matrix mvp;
    Eigen::Vector4f colorFade;
};

static_assert(sizeof(CometParams) == 208);

class CometRenderer
{
public:
    explicit CometRenderer(Renderer &renderer);
    ~CometRenderer();
    CometRenderer(const CometRenderer&) = delete;
    CometRenderer(CometRenderer&&) = delete;
    CometRenderer& operator=(const CometRenderer&) = delete;
    CometRenderer& operator=(CometRenderer&&) = delete;

    void beginFrame() { m_nextStream = 0; }
    void render(const Body &body,
                const Observer &observer,
                const Eigen::Vector3f &pos,
                float dustTailLength,
                float discSizeInPixels,
                const Matrices &m,
                gpu::RenderPassEncoder* pass);

private:

    struct CometTailVertex
    {
        Eigen::Vector3f point;
        float brightness;
    };

    struct Stream
    {
        gpu::Buffer::SharedPtr vertices, indices, uniform;
        gpu::VertexObject object;
    };
    struct Pipeline
    {
        gpu::RenderTarget::Layout target;
        bool transparent;
        std::unique_ptr<gpu::RenderPipeline> pipeline;
    };
    Stream createStream(int brightnessLoc);

    Renderer                          &m_renderer;
    CelestiaGLProgram                 *m_prog{ nullptr };
    std::unique_ptr<CometTailVertex[]> m_vertices;
    std::unique_ptr<std::uint16_t[]>   m_indices;
    std::vector<Stream> m_streams;
    std::vector<Pipeline> m_pipelines;
    std::size_t m_nextStream{};
};

} // namespace celestia::render
