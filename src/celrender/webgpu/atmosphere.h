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
#include <unordered_map>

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
    enum class Sampling
    {
        Adaptive,
        PerSample,
    };

    struct DepthInterval
    {
        float nearPlane;
        float farPlane;
        float minDepth;
        float maxDepth;
    };

    explicit AtmospherePipeline(Context& context, Sampling sampling = Sampling::Adaptive) :
        m_context(context), m_sampling(sampling) {}
    bool encode(const wgpu::CommandEncoder&, const RenderTarget&, const ScatteringParameters&,
                float verticalFov, std::span<const DepthInterval>, std::string& error,
                const Texture2D* ringTexture = nullptr,
                const wgpu::RenderPassEncoder& passOverride = nullptr, bool useSceneDepth = true);

private:
    bool initialize(const RenderTarget&, const ScatteringSpecialization&, bool useSceneDepth, std::string& error);
    Context& m_context;
    Sampling m_sampling;
    std::array<std::array<wgpu::RenderPipeline, 2>, 2> m_pipelines;
    std::unordered_map<std::uint32_t, decltype(m_pipelines)> m_specializedPipelines;
    unsigned int m_passCount{ 2 };
    unsigned int m_variantCount{ 1 };
    std::uint32_t m_samples{ 0 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
    std::unique_ptr<Texture2D> m_white;
    wgpu::Buffer m_emptyVirtualMapping;
};

} // namespace celestia::render::webgpu
