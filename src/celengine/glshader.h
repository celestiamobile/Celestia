// Copyright (C) 2001-2006, Chris Laurel <claurel@shatters.net>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <iosfwd>

#include <celrender/shaderprogram.h>

using FloatShaderParameter = celestia::gpu::ShaderParameter<float>;
using IntegerShaderParameter = celestia::gpu::ShaderParameter<int>;
using Vec2ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector2f>;
using Vec3ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector3f>;
using Vec4ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector4f>;
using Mat3ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Matrix3f>;
using Mat4ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Matrix4f>;

extern std::ostream* g_shaderLogFile;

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
