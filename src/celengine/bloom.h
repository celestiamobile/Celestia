// Copyright (C) 2026 Celestia Development Team. All rights reserved.
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include "framebuffer.h"

#include <celrender/vertexobject.h>
#include <memory>
#include <vector>

class Renderer;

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
    bool                                            m_initialized{ false };
};
