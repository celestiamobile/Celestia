// Copyright (C) 2001-2006, Chris Laurel <claurel@shatters.net>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/shaderprogram.h>

namespace celestia::gl
{
class Buffer;
struct ProgramBindings
{
    unsigned int textureMask{};
    unsigned int volumeMask{};
    std::size_t blockCount{};
    gpu::TextureSlot depthTexture{};
    bool multisampleDepth{};
};
ProgramBindings programBindings(const gpu::ShaderProgram&);
bool bindUniformBuffer(const gpu::ShaderProgram&, unsigned int slot, const Buffer&, std::size_t offset);
}
