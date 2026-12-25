// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include "framebuffer.h"

#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include <memory>
#include <vector>

class Renderer;

struct alignas(16) BloomUpsampleParams
{
    static constexpr unsigned int Slot = 1;
    float width;
    float height;
    float zeroBorder;
    float padding{};
};

// Per-view workspace. Consumes the resolved HDR scene without modifying it.
class Bloom
{
public:
    bool   render(Renderer &, const FramebufferObject &);
    const FramebufferObject* output() const
    {
        return m_levels.front().get();
    }

private:
    bool initialize(celestia::gpu::Device&, unsigned int width, unsigned int height);

    std::vector<std::unique_ptr<FramebufferObject>> m_levels;
    celestia::gpu::VertexObject                      m_quad;
    std::unique_ptr<celestia::gpu::SamplerState>    m_sampler;
    std::unique_ptr<celestia::gpu::RenderPipeline>  m_prefilter, m_down, m_coarseDown, m_up, m_coarseUp;
    celestia::gpu::Buffer::SharedPtr                m_params;
    std::size_t                                     m_borderOffset{};
    unsigned int                                    m_sceneWidth{};
    unsigned int                                    m_sceneHeight{};
};
