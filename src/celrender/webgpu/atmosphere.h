// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <span>
#include <string>

#include <webgpu/webgpu_cpp.h>

#include "scattering.h"
#include "texture.h"

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class AtmospherePipeline
{
public:
    struct DepthInterval
    {
        float nearPlane;
        float farPlane;
        float minDepth;
        float maxDepth;
    };

    explicit AtmospherePipeline(Context& context) : m_context(context) {}
    bool encode(const wgpu::CommandEncoder&, const RenderTarget&, const ScatteringParameters&,
                float verticalFov, std::span<const DepthInterval>, std::string& error,
                const Texture2D* ringTexture = nullptr);

private:
    bool initialize(const RenderTarget&, std::string& error);
    Context& m_context;
    std::array<wgpu::RenderPipeline, 2> m_pipelines;
    unsigned int m_passCount{ 2 };
    std::uint32_t m_samples{ 0 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
    std::unique_ptr<Texture2D> m_white;
    wgpu::Buffer m_emptyVirtualMapping;
};

} // namespace celestia::render::webgpu
