// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "atmosphere.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "atmosphereshader.h"
#include "buffer.h"
#include "context.h"
#include "rendertarget.h"

namespace celestia::render::webgpu
{

bool
AtmospherePipeline::initialize(const RenderTarget& target, const ScatteringSpecialization& specialization,
                               bool useSceneDepth, std::string& error)
{
    auto key = specialization.key | (static_cast<std::uint32_t>(useSceneDepth) << 18);
    if (m_samples != target.samples() || m_format != target.format())
        m_specializedPipelines.clear();
    if (auto found = m_specializedPipelines.find(key); found != m_specializedPipelines.end())
    {
        m_pipelines = found->second;
        return true;
    }
    std::string depthCode = !useSceneDepth
        ? "fn loadDepth(pixel: vec2i, sample: u32) -> f32 { return 1.0; }\n"
        : target.samples() == 1
        ? "@group(0) @binding(1) var depthTexture: texture_depth_2d;\n"
          "fn loadDepth(pixel: vec2i, sample: u32) -> f32 {\n"
          "    if readSceneDepth { return textureLoad(depthTexture, pixel, 0); }\n"
          "    return 1.0;\n}\n"
        : "@group(0) @binding(1) var depthTexture: texture_depth_multisampled_2d;\n"
          "fn loadDepth(pixel: vec2i, sample: u32) -> f32 {\n"
          "    if readSceneDepth { return textureLoad(depthTexture, pixel, sample); }\n"
          "    return 1.0;\n}\n";
    depthCode += "override readSceneDepth: bool = true;\n";
    std::vector<wgpu::ConstantEntry> constants(specialization.constants.begin(), specialization.constants.end());
    constants.push_back({ .key = "readSceneDepth", .value = useSceneDepth ? 1.0 : 0.0 });
    bool dualSource = m_context.device().HasFeature(wgpu::FeatureName::DualSourceBlending);
    std::array<std::array<wgpu::RenderPipeline, 2>, 2> pipelines;
    m_passCount = dualSource ? 1u : 2u;
    m_variantCount = target.samples() > 1 && m_sampling == Sampling::Adaptive ? 2u : 1u;
    for (unsigned int variant = 0; variant < m_variantCount; ++variant)
    {
        bool perSample = target.samples() > 1 &&
                         (m_sampling == Sampling::PerSample || variant != 0);
        std::string code = dualSource ? "enable dual_source_blending;\n" : "";
        code += depthCode;
        code += "struct ScreenVertex {\n"
                "    @builtin(position) position: vec4f,\n"
                "    @location(0) @interpolate(linear";
        code += perSample ? ", sample" : "";
        code += ") uv: vec2f,\n}\n";
        code += AtmosphereShader;
        if (dualSource)
            code += R"wgsl(
struct AtmosphereOutput {
    @location(0) @blend_src(0) light: vec4f,
    @location(0) @blend_src(1) transmission: vec4f,
}
)wgsl";
        code += "@fragment\nfn fs(vertex: ScreenVertex";
        code += perSample ? ", @builtin(sample_index) sample: u32" : "";
        code += dualSource ? ") -> AtmosphereOutput {\n" : ") -> @location(0) vec4f {\n";
        code += "    let pixel = vec2i(vertex.position.xy);\n";
        if (m_variantCount > 1)
        {
            code += "    let depths = vec4f(loadDepth(pixel, 0u), loadDepth(pixel, 1u),\n"
                    "                       loadDepth(pixel, 2u), loadDepth(pixel, 3u));\n";
            code += perSample ? "    if coherentPixel(pixel, depths) {\n"
                              : "    if !coherentPixel(pixel, depths) {\n";
            code += "        discard;\n";
            code += dualSource
                ? "        return AtmosphereOutput(vec4f(0), vec4f(1));\n    }\n"
                : "        return vec4f(0);\n    }\n";
            code += perSample ? "    let depth = depths[sample];\n"
                              : "    let depth = dot(depths, vec4f(0.25));\n";
        }
        else
            code += perSample ? "    let depth = loadDepth(pixel, sample);\n"
                              : "    let depth = loadDepth(pixel, 0u);\n";
        code += "    let result = scatter(vertex, depth);\n";
        code += dualSource
            ? "    return AtmosphereOutput(vec4f(result.light, 0), vec4f(result.transmission, 1));\n}\n"
            : "    return vec4f(select(result.transmission, result.light, parameters.component.x != 0u), 1);\n}\n";
        wgpu::ShaderSourceWGSL source;
        source.code = code.c_str();
        wgpu::ShaderModuleDescriptor shaderDescriptor;
        shaderDescriptor.label = "Celestia depth-aware atmosphere";
        shaderDescriptor.nextInChain = &source;
        auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);
        for (unsigned int i = 0; i < m_passCount; ++i)
        {
            wgpu::BlendState blend;
            blend.color.srcFactor = dualSource || i != 0 ? wgpu::BlendFactor::One : wgpu::BlendFactor::Zero;
            blend.color.dstFactor = dualSource ? wgpu::BlendFactor::Src1 :
                                    i == 0 ? wgpu::BlendFactor::Src : wgpu::BlendFactor::One;
            blend.alpha.srcFactor = wgpu::BlendFactor::Zero;
            blend.alpha.dstFactor = wgpu::BlendFactor::One;
            wgpu::ColorTargetState color;
            color.format = target.format();
            color.blend = &blend;
            wgpu::FragmentState fragment;
            fragment.module = shader;
            fragment.entryPoint = "fs";
            fragment.constantCount = constants.size();
            fragment.constants = constants.data();
            fragment.targetCount = 1;
            fragment.targets = &color;
            wgpu::RenderPipelineDescriptor descriptor;
            descriptor.label = dualSource ? "Celestia single-pass atmosphere" :
                               i == 0 ? "Celestia atmospheric transmission" : "Celestia atmospheric scattering";
            descriptor.vertex.module = shader;
            descriptor.vertex.entryPoint = "vs";
            descriptor.fragment = &fragment;
            descriptor.multisample.count = target.samples();
            wgpu::DepthStencilState depth;
            depth.format = RenderTarget::DepthFormat;
            depth.depthCompare = wgpu::CompareFunction::Always;
            depth.depthWriteEnabled = false;
            descriptor.depthStencil = &depth;
            pipelines[variant][i] = m_context.device().CreateRenderPipeline(&descriptor);
        }
    }
    if (!m_context.healthy())
    {
        error = "Could not initialize the WebGPU atmosphere pipelines.";
        return false;
    }
    m_pipelines = std::move(pipelines);
    m_specializedPipelines.emplace(key, m_pipelines);
    const std::array<std::byte, 64> emptyMapping{};
    m_emptyVirtualMapping = uploadBuffer(m_context, emptyMapping, wgpu::BufferUsage::Storage, error);
    if (m_emptyVirtualMapping == nullptr)
        return false;
    m_samples = target.samples();
    m_format = target.format();
    return true;
}

bool
AtmospherePipeline::encode(const wgpu::CommandEncoder& encoder, const RenderTarget& target,
                            const ScatteringParameters& scattering, float fov,
                            std::span<const DepthInterval> intervals, std::string& error,
                            const Texture2D* ringTexture, const wgpu::RenderPassEncoder& passOverride,
                            bool useSceneDepth)
{
    error.clear();
    if (target.width() == 0 || target.height() == 0 || !m_context.healthy() ||
        !scattering.valid() || intervals.empty() ||
        ((scattering.rings.geometry[2] != 0 ||
          std::ranges::any_of(std::span(scattering.additionalLights).first(
                                  static_cast<std::size_t>(scattering.integration[1])),
                              [](const auto& light) { return light.rings.geometry[2] != 0; })) &&
         ringTexture == nullptr) ||
        intervals.size_bytes() > m_context.limits().maxStorageBufferBindingSize ||
        !std::isfinite(fov) || fov <= 0 || fov >= std::numbers::pi_v<float> ||
        !std::ranges::all_of(intervals, [](const auto& interval)
        {
            return std::isfinite(interval.nearPlane) && std::isfinite(interval.farPlane) &&
                std::isfinite(interval.minDepth) && std::isfinite(interval.maxDepth) &&
                interval.nearPlane > 0 && interval.farPlane > interval.nearPlane &&
                interval.minDepth >= 0 && interval.maxDepth <= 1 && interval.minDepth < interval.maxDepth;
        }))
    {
        error = "Invalid WebGPU atmosphere, camera, depth intervals, or unhealthy device.";
        return false;
    }
    if (scattering.radiusScaleHeights[0] == 0)
        return true;
    if (!initialize(target, ScatteringSpecialization(scattering), useSceneDepth, error))
        return false;
    if (ringTexture == nullptr)
    {
        if (m_white == nullptr)
        {
            const std::array<unsigned char, 4> white{ 255, 255, 255, 255 };
            m_white = Texture2D::create(m_context, 1, 1, std::as_bytes(std::span(white)), {}, error);
            if (m_white == nullptr)
                return false;
        }
        ringTexture = m_white.get();
    }
    struct Uniforms
    {
        ScatteringParameters scattering;
        std::array<float, 4> camera;
        std::array<std::uint32_t, 4> pass;
    };
    float tangent = std::tan(fov * 0.5f);
    Uniforms uniforms{
        scattering,
        { tangent * static_cast<float>(target.width()) / static_cast<float>(target.height()),
          tangent, static_cast<float>(target.width()), static_cast<float>(target.height()) },
        {},
    };
    auto depths = uploadBuffer(m_context, std::as_bytes(intervals), wgpu::BufferUsage::Storage, error);
    if (depths == nullptr)
        return false;
    auto pass = passOverride != nullptr ? passOverride
        : target.beginPass(encoder, {}, false, false, true, nullptr, true);
    for (unsigned int variant = 0; variant < m_variantCount; ++variant)
    for (unsigned int i = 0; i < m_passCount; ++i)
    {
        uniforms.pass[0] = i;
        auto buffer = uploadUniforms(m_context, std::as_bytes(std::span(&uniforms, 1)), error);
        if (buffer.buffer == nullptr)
        {
            if (passOverride == nullptr)
                pass.End();
            return false;
        }
        std::array<wgpu::BindGroupEntry, 6> entries{};
        entries[0].binding = 0;
        entries[0].buffer = buffer.buffer;
        entries[0].offset = buffer.offset;
        entries[0].size = sizeof(Uniforms);
        entries[1].binding = 1;
        entries[1].textureView = target.depthView();
        entries[2].binding = 2;
        entries[2].buffer = depths;
        entries[2].size = intervals.size_bytes();
        entries[3].binding = 3;
        entries[3].textureView = ringTexture->arrayView();
        entries[4].binding = 4;
        entries[4].sampler = ringTexture->sampler();
        entries[5].binding = 21;
        entries[5].buffer = ringTexture->virtualMapping() != nullptr
            ? ringTexture->virtualMapping() : m_emptyVirtualMapping;
        wgpu::BindGroupDescriptor descriptor;
        descriptor.layout = m_pipelines[variant][i].GetBindGroupLayout(0);
        if (!useSceneDepth)
            std::swap(entries[1], entries[5]);
        descriptor.entryCount = entries.size() - (useSceneDepth ? 0 : 1);
        descriptor.entries = entries.data();
        auto group = m_context.device().CreateBindGroup(&descriptor);
        pass.SetPipeline(m_pipelines[variant][i]);
        pass.SetBindGroup(0, group);
        pass.Draw(3);
    }
    if (passOverride == nullptr)
        pass.End();
    if (!m_context.healthy())
    {
        error = "WebGPU reported an error while composing an atmosphere.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
