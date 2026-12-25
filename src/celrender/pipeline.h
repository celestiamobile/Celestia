// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/pipelinestate.h>
#include <celrender/rendertarget.h>
#include <celrender/vertexobject.h>

namespace celestia::gpu
{

class ShaderProgram;

// Borrowed for the bind call. Buffer identities and target dimensions are not
// part of pipeline compatibility.
struct PipelineDescriptor
{
    const ShaderProgram& program;
    VertexObject::Layout vertices;
    RenderTarget::Layout target;
    PipelineState state;
    bool transparentBackground;
};

} // namespace celestia::gpu
