// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include "framebuffer.h"

#include <celrender/buffer.h>
#include <celrender/commandencoder.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include <memory>
#include <vector>

class Renderer;

namespace celestia::engine
{
bool initializeFullscreenQuad(gpu::Device&, gpu::VertexObject&);
}

struct alignas(16) BloomParams
{
    static constexpr unsigned int Slot = 1;
    float width;
    float height;
    float zeroBorder;
    float sceneScale;
    float radius;
    float threshold;
    float saturation;
    float rayLength;
};

// Per-view workspace. Consumes the resolved HDR scene without modifying it.
class Bloom
{
public:
    bool render(Renderer&, const FramebufferObject&, float sceneScale);
    bool encode(Renderer&, celestia::gpu::CommandEncoder&, const FramebufferObject&, float sceneScale);
    static bool downsample(celestia::gpu::CommandEncoder& encoder, FramebufferObject& target,
                           const FramebufferObject& source, const celestia::gpu::RenderPipeline& pipeline,
                           const celestia::gpu::SamplerState& sampler, celestia::gpu::VertexObject& quad,
                           celestia::gpu::Buffer* params)
    {
        auto* pass = encoder.beginRenderPass({ target, { .discard = celestia::gpu::Attachment::Color } });
        if (!pass)
            return false;
        const bool drawn = pass->setPipeline(pipeline) && pass->setColorTexture(0, source, sampler)
            && (!params || pass->setUniformBuffer(BloomParams::Slot, *params)) && pass->draw(quad);
        return pass->end() && drawn;
    }

    const FramebufferObject* output() const
    {
        return m_levels.front().get();
    }

private:
    bool initialize(celestia::gpu::Device&, unsigned int width, unsigned int height, float sceneScale,
                    float radius, float glareExposure);

    std::vector<std::unique_ptr<FramebufferObject>> m_levels;
    celestia::gpu::VertexObject                      m_quad;
    std::unique_ptr<celestia::gpu::SamplerState>    m_sampler;
    std::unique_ptr<celestia::gpu::RenderPipeline>  m_prefilter, m_down, m_coarseDown, m_up, m_coarseUp;
    std::unique_ptr<celestia::gpu::RenderPipeline>  m_glare;
    std::unique_ptr<celestia::gpu::SampledTexture>  m_starburst;
    celestia::gpu::Buffer::SharedPtr                m_params;
    std::size_t                                     m_borderOffset{};
    unsigned int                                    m_sceneWidth{};
    unsigned int                                    m_sceneHeight{};
    float                                           m_sceneScale{};
    float                                           m_radius{};
    float                                           m_glareExposure{};
};
