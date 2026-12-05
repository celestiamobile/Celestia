// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "mesh.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#include "buffer.h"
#include "context.h"
#include "meshshader.h"
#include "rendertarget.h"
#include "texture.h"

namespace celestia::render::webgpu
{

namespace
{

template<typename T>
bool finite(const T& values)
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

float lengthSquared(const std::array<float, 3>& vector)
{
    return vector[0] * vector[0] + vector[1] * vector[1] + vector[2] * vector[2];
}

struct Uniforms
{
    std::array<float, 16> clipFromModel;
    std::array<float, 16> normalFromModel;
    std::array<float, 16> viewFromModel;
    std::array<float, 4> lightDirectionAmbient;
    std::array<float, 4> lightColor;
    std::array<float, 4> diffuseColor;
    std::array<float, 4> specularColorPower;
    std::array<float, 4> emissiveColorLunar;
    std::array<std::uint32_t, 4> maps;
    std::array<float, 4> uvTransform;
    std::array<std::uint32_t, 4> virtualMaps;
    std::array<float, 4> effects;
    std::array<float, 4> planetAxes;
    std::array<float, 4> lightModel;
    std::array<float, 4> eyeModel;
    ScatteringParameters atmosphere;
    std::array<float, 4> cloudShadow;
    EclipseShadows eclipses;
    RingShadowParameters ringShadow;
    std::array<float, 4> raster;
    std::array<AdditionalLight, 7> additionalLights;
};

static_assert(sizeof(Uniforms) == 5856);

} // namespace

std::unique_ptr<Mesh>
Mesh::create(Context& context, std::span<const MeshVertex> vertices,
              std::span<const std::uint32_t> indices, std::string& error, wgpu::PrimitiveTopology topology)
{
    error.clear();
    if ((topology != wgpu::PrimitiveTopology::TriangleList && topology != wgpu::PrimitiveTopology::LineList) ||
        vertices.empty() || indices.empty() ||
        indices.size() % (topology == wgpu::PrimitiveTopology::LineList ? 2 : 3) != 0 ||
        indices.size() > std::numeric_limits<std::uint32_t>::max() ||
        vertices.size_bytes() > context.limits().maxBufferSize ||
        indices.size_bytes() > context.limits().maxBufferSize ||
        !std::ranges::all_of(indices, [&](auto index) { return index < vertices.size(); }))
    {
        error = "Invalid WebGPU mesh topology, buffer size, or indices.";
        return nullptr;
    }
    auto invalid = std::ranges::find_if(vertices, [](const auto& vertex)
        {
            float normalLength = lengthSquared(vertex.normal);
            return !finite(vertex.position) || !finite(vertex.normal) || !finite(vertex.uv) || !finite(vertex.color) ||
                   !finite(vertex.billboard) || vertex.billboard[2] < 0 ||
                   !std::isfinite(normalLength);
        });
    if (invalid != vertices.end())
    {
        error = "Invalid WebGPU mesh vertex " + std::to_string(invalid - vertices.begin()) +
                " (normal length squared: " + std::to_string(lengthSquared(invalid->normal)) + ").";
        return nullptr;
    }
    auto mesh = std::unique_ptr<Mesh>(new Mesh());
    mesh->m_vertices = uploadBuffer(context, std::as_bytes(vertices), wgpu::BufferUsage::Vertex, error);
    if (mesh->m_vertices == nullptr)
        return nullptr;
    mesh->m_indices = uploadBuffer(context, std::as_bytes(indices), wgpu::BufferUsage::Index, error);
    if (mesh->m_indices == nullptr)
        return nullptr;
    mesh->m_indexCount = static_cast<std::uint32_t>(indices.size());
    mesh->m_topology = topology;
    return mesh;
}

void
Mesh::draw(const wgpu::RenderPassEncoder& pass) const
{
    draw(pass, { 0, m_indexCount });
}

bool
Mesh::contains(const Range& range) const
{
    auto size = m_topology == wgpu::PrimitiveTopology::LineList ? 2u : 3u;
    return range.indexCount > 0 && range.indexCount % size == 0 && range.firstIndex % size == 0 &&
           range.firstIndex < m_indexCount && range.indexCount <= m_indexCount - range.firstIndex;
}

void
Mesh::draw(const wgpu::RenderPassEncoder& pass, const Range& range) const
{
    pass.SetVertexBuffer(0, m_vertices);
    pass.SetIndexBuffer(m_indices, wgpu::IndexFormat::Uint32);
    pass.DrawIndexed(range.indexCount, 1, range.firstIndex);
}

bool
LitMeshPipeline::initialize(const Options& options, std::string& error)
{
    error.clear();
    if ((options.samples != 1 && options.samples != 4) || !m_context.healthy() ||
        (options.topology != wgpu::PrimitiveTopology::TriangleList &&
         options.topology != wgpu::PrimitiveTopology::LineList))
    {
        error = "Invalid WebGPU mesh pipeline topology, sample count, or unhealthy device.";
        return false;
    }
    wgpu::ShaderSourceWGSL source;
    source.code = MeshShader;
    wgpu::ShaderModuleDescriptor shaderDescriptor;
    shaderDescriptor.label = "Celestia diffuse mesh";
    shaderDescriptor.nextInChain = &source;
    m_shader = m_context.device().CreateShaderModule(&shaderDescriptor);
    std::array<wgpu::BindGroupLayoutEntry, 22> entries{};
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        auto& entry = entries[i];
        entry.binding = static_cast<std::uint32_t>(i);
        entry.visibility = wgpu::ShaderStage::Fragment;
        if (i == 0)
        {
            entry.visibility |= wgpu::ShaderStage::Vertex;
            entry.buffer.type = wgpu::BufferBindingType::Uniform;
            entry.buffer.hasDynamicOffset = true;
            entry.buffer.minBindingSize = sizeof(Uniforms);
        }
        else if (i == 1 || (i >= 3 && i <= 8))
        {
            entry.texture.sampleType = wgpu::TextureSampleType::Float;
            entry.texture.viewDimension = wgpu::TextureViewDimension::e2DArray;
        }
        else if (i == 2 || i == 9 || (i >= 16 && i <= 20))
            entry.sampler.type = wgpu::SamplerBindingType::Filtering;
        else
            entry.buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
    }
    wgpu::BindGroupLayoutDescriptor groupLayout;
    groupLayout.entryCount = entries.size();
    groupLayout.entries = entries.data();
    m_bindGroupLayout = m_context.device().CreateBindGroupLayout(&groupLayout);
    wgpu::PipelineLayoutDescriptor layout;
    layout.bindGroupLayoutCount = 1;
    layout.bindGroupLayouts = &m_bindGroupLayout;
    m_pipelineLayout = m_context.device().CreatePipelineLayout(&layout);
    auto pipeline = createPipeline(options, {}, {});
    if (!m_context.healthy())
    {
        error = "Could not initialize the WebGPU lit mesh pipeline.";
        return false;
    }
    m_pipeline = std::move(pipeline);
    const std::array<std::byte, 64> emptyMapping{};
    m_emptyVirtualMapping = uploadBuffer(m_context, emptyMapping, wgpu::BufferUsage::Storage, error);
    if (m_emptyVirtualMapping == nullptr)
        return false;
    m_options = options;
    m_materialPipelines.clear();
    m_bindGroup = nullptr;
    m_bindGroupResources.fill(nullptr);
    m_topology = options.topology;
    return true;
}

wgpu::RenderPipeline
LitMeshPipeline::createPipeline(const Options& options,
                                std::span<const wgpu::ConstantEntry> vertexConstants,
                                std::span<const wgpu::ConstantEntry> fragmentConstants) const
{
    std::array<wgpu::VertexAttribute, 5> attributes{};
    attributes[0] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(MeshVertex, position), .shaderLocation = 0 };
    attributes[1] = { .format = wgpu::VertexFormat::Float32x3,
                      .offset = offsetof(MeshVertex, normal), .shaderLocation = 1 };
    attributes[2] = { .format = wgpu::VertexFormat::Float32x2,
                      .offset = offsetof(MeshVertex, uv), .shaderLocation = 2 };
    attributes[3] = { .format = wgpu::VertexFormat::Float32x4,
                      .offset = offsetof(MeshVertex, color), .shaderLocation = 3 };
    attributes[4] = { .format = wgpu::VertexFormat::Float32x4,
                      .offset = offsetof(MeshVertex, billboard), .shaderLocation = 4 };
    wgpu::VertexBufferLayout vertices;
    vertices.arrayStride = sizeof(MeshVertex);
    vertices.attributeCount = attributes.size();
    vertices.attributes = attributes.data();
    wgpu::BlendState blend;
    blend.color.srcFactor = wgpu::BlendFactor::SrcAlpha;
    blend.color.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
    blend.alpha.srcFactor = wgpu::BlendFactor::One;
    blend.alpha.dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha;
    if (options.blend == Options::Blend::Additive)
    {
        blend.color.dstFactor = wgpu::BlendFactor::One;
        blend.alpha.dstFactor = wgpu::BlendFactor::One;
    }
    else if (options.blend == Options::Blend::Premultiplied)
    {
        blend.color.srcFactor = wgpu::BlendFactor::One;
    }
    wgpu::ColorTargetState target;
    target.format = options.colorFormat;
    target.blend = options.alphaBlend || options.blend != Options::Blend::Opaque ? &blend : nullptr;
    wgpu::FragmentState fragment;
    fragment.module = m_shader;
    fragment.entryPoint = "fs";
    fragment.constantCount = fragmentConstants.size();
    fragment.constants = fragmentConstants.data();
    fragment.targetCount = 1;
    fragment.targets = &target;
    wgpu::DepthStencilState depth;
    depth.format = RenderTarget::DepthFormat;
    depth.depthWriteEnabled = options.depthWrite;
    depth.depthCompare = options.depthTest ? wgpu::CompareFunction::LessEqual : wgpu::CompareFunction::Always;
    wgpu::RenderPipelineDescriptor descriptor;
    descriptor.label = "Celestia lit textured mesh";
    descriptor.layout = m_pipelineLayout;
    descriptor.vertex.module = m_shader;
    descriptor.vertex.entryPoint = "vs";
    descriptor.vertex.constantCount = vertexConstants.size();
    descriptor.vertex.constants = vertexConstants.data();
    descriptor.vertex.bufferCount = 1;
    descriptor.vertex.buffers = &vertices;
    descriptor.fragment = &fragment;
    descriptor.depthStencil = &depth;
    descriptor.multisample.count = options.samples;
    descriptor.primitive.cullMode = options.cullMode;
    descriptor.primitive.topology = options.topology;
    return m_context.device().CreateRenderPipeline(&descriptor);
}

bool
LitMeshPipeline::draw(const wgpu::RenderPassEncoder& pass, const Mesh& mesh, const Texture2D& texture,
                      const Parameters& parameters, std::string& error,
                      std::optional<Mesh::Range> range, const Maps* maps) const
{
    error.clear();
    float lightLength = lengthSquared(parameters.lightDirection);
    if (m_pipeline == nullptr || !m_context.healthy() || mesh.topology() != m_topology ||
        (range.has_value() && !mesh.contains(*range)) ||
        !finite(parameters.clipFromModel) || !finite(parameters.normalFromModel) ||
        !finite(parameters.viewFromModel) || !finite(parameters.specularColor) ||
        !finite(parameters.emissiveColor) || !std::isfinite(parameters.specularPower) ||
        parameters.specularPower < 0 || !std::isfinite(parameters.lunarLambert) ||
        !finite(parameters.lightDirection) || lightLength <= 0.0f || !std::isfinite(lightLength) ||
        !std::isfinite(parameters.lightApparentSize) || parameters.lightApparentSize < 0 ||
        !finite(parameters.lightColor) || !finite(parameters.diffuseColor) ||
        parameters.additionalLightCount > parameters.additionalLights.size() ||
        static_cast<std::uint32_t>(parameters.lighting) >
            static_cast<std::uint32_t>(Parameters::Lighting::Unlit) ||
        !std::ranges::all_of(parameters.additionalLights, [](const auto& light) { return light.valid(); }) ||
        !finite(parameters.uvTransform) || !std::isfinite(parameters.cloudHorizon) ||
        parameters.cloudHorizon < 0 || parameters.cloudHorizon > 1 ||
        !finite(parameters.ringRadii) || parameters.ringRadii[0] <= 0 ||
        parameters.ringRadii[1] <= parameters.ringRadii[0] ||
        !finite(parameters.planetAxes) || std::ranges::any_of(parameters.planetAxes, [](float v) { return v <= 0; }) ||
        !finite(parameters.lightModel) || lengthSquared(parameters.lightModel) <= 0 ||
        !finite(parameters.eyeModel) || !std::isfinite(parameters.ringHalf) ||
        !std::isfinite(parameters.ringSplitRadius) || parameters.ringSplitRadius <= 0 ||
        !parameters.atmosphere.valid() || !parameters.eclipses.valid() || !parameters.ringShadow.valid() ||
        ((parameters.ringShadow.geometry[2] != 0 || parameters.atmosphere.rings.geometry[2] != 0 ||
          std::ranges::any_of(std::span(parameters.additionalLights).first(parameters.additionalLightCount),
                              [](const auto& light) { return light.rings.geometry[2] != 0; }) ||
          std::ranges::any_of(std::span(parameters.atmosphere.additionalLights).first(
                                  static_cast<std::size_t>(parameters.atmosphere.integration[1])),
                              [](const auto& light) { return light.rings.geometry[2] != 0; })) &&
         (maps == nullptr || maps->ringShadow == nullptr)) ||
        !std::isfinite(parameters.cloudShadowOffset) ||
        !finite(parameters.raster) || parameters.raster[0] <= 0 || parameters.raster[1] <= 0 ||
        parameters.raster[2] <= 0 || parameters.raster[3] <= 0 ||
        !std::isfinite(parameters.ambientLight) || parameters.ambientLight < 0.0f)
    {
        error = "Invalid WebGPU lit mesh pipeline, matrices, lighting, or unhealthy device.";
        return false;
    }
    Uniforms uniforms{
        parameters.clipFromModel, parameters.normalFromModel, parameters.viewFromModel,
        { parameters.lightDirection[0], parameters.lightDirection[1], parameters.lightDirection[2],
          parameters.ambientLight },
        { parameters.lightColor[0], parameters.lightColor[1], parameters.lightColor[2], 0.0f },
        parameters.diffuseColor,
        { parameters.specularColor[0], parameters.specularColor[1], parameters.specularColor[2],
          parameters.specularPower },
        { parameters.emissiveColor[0], parameters.emissiveColor[1], parameters.emissiveColor[2],
          parameters.lunarLambert },
        { (maps != nullptr && maps->normal != nullptr ? 1u : 0u) |
          (maps != nullptr && maps->specular != nullptr ? 2u : 0u) |
          (maps != nullptr && maps->emissive != nullptr ? 4u : 0u) |
          (maps != nullptr && maps->overlay != nullptr ? 8u : 0u) |
          (maps != nullptr && maps->normalInAlphaGreen ? 16u : 0u) |
          (maps != nullptr && maps->specularInDiffuseAlpha ? 32u : 0u) |
          (maps != nullptr && maps->cloudShadow != nullptr ? 64u : 0u),
          parameters.nightMap ? 1u : 0u, static_cast<std::uint32_t>(parameters.lighting),
          parameters.additionalLightCount },
        parameters.uvTransform,
        { (texture.virtualMapping() != nullptr ? 1u : 0u) |
          (maps != nullptr && maps->normal != nullptr && maps->normal->virtualMapping() != nullptr ? 2u : 0u) |
          (maps != nullptr && maps->specular != nullptr && maps->specular->virtualMapping() != nullptr ? 4u : 0u) |
          (maps != nullptr && maps->emissive != nullptr && maps->emissive->virtualMapping() != nullptr ? 8u : 0u) |
          (maps != nullptr && maps->overlay != nullptr && maps->overlay->virtualMapping() != nullptr ? 16u : 0u) |
          (maps != nullptr && maps->cloudShadow != nullptr && maps->cloudShadow->virtualMapping() != nullptr ? 32u : 0u),
          0, 0, 0 },
        { parameters.cloudHorizon, parameters.ringRadii[0], parameters.ringRadii[1], parameters.ringHalf },
        { parameters.planetAxes[0], parameters.planetAxes[1], parameters.planetAxes[2], parameters.ringSplitRadius },
        { parameters.lightModel[0], parameters.lightModel[1], parameters.lightModel[2], 0 },
        { parameters.eyeModel[0], parameters.eyeModel[1], parameters.eyeModel[2], 0 },
        parameters.atmosphere,
        { parameters.cloudShadowOffset, 0, 0, 0 },
        parameters.eclipses,
        parameters.ringShadow,
        parameters.raster,
        parameters.additionalLights,
    };
    ScatteringSpecialization scattering(parameters.atmosphere);
    auto primaryEclipses = parameters.eclipses.activeSpan();
    std::uint32_t otherEclipses = 0;
    bool rings = parameters.ringShadow.geometry[2] != 0;
    for (const auto& light : std::span(parameters.additionalLights).first(parameters.additionalLightCount))
    {
        otherEclipses = std::max(otherEclipses, light.eclipses.activeSpan());
        rings |= light.rings.geometry[2] != 0;
    }
    bool specular = std::ranges::any_of(parameters.specularColor, [](float value) { return value != 0; });
    bool lunar = parameters.lunarLambert != 0;
    bool eclipses = primaryEclipses != 0 || otherEclipses != 0;
    std::uint64_t materialKey = uniforms.maps[0] |
        (static_cast<std::uint64_t>(uniforms.maps[1]) << 7) |
        (static_cast<std::uint64_t>(uniforms.maps[2]) << 8) |
        (static_cast<std::uint64_t>(uniforms.maps[3]) << 11) |
        (static_cast<std::uint64_t>(uniforms.virtualMaps[0]) << 14) |
        (static_cast<std::uint64_t>(scattering.key) << 20) |
        (static_cast<std::uint64_t>(eclipses) << 38) |
        (static_cast<std::uint64_t>(rings) << 39) |
        (static_cast<std::uint64_t>(specular) << 40) |
        (static_cast<std::uint64_t>(lunar) << 41) |
        (static_cast<std::uint64_t>(primaryEclipses) << 42) |
        (static_cast<std::uint64_t>(otherEclipses) << 45);
    auto found = m_materialPipelines.find(materialKey);
    if (found == m_materialPipelines.end())
    {
        const std::array<wgpu::ConstantEntry, 2> vertexConstants{
            wgpu::ConstantEntry{ .key = "specializeMaterial", .value = 1 },
            wgpu::ConstantEntry{ .key = "materialLighting", .value = static_cast<double>(uniforms.maps[2]) },
        };
        std::vector<wgpu::ConstantEntry> fragmentConstants{
            vertexConstants[0],
            vertexConstants[1],
            wgpu::ConstantEntry{ .key = "materialFeatures", .value = static_cast<double>(uniforms.maps[0]) },
            wgpu::ConstantEntry{ .key = "materialNightMap", .value = static_cast<double>(uniforms.maps[1]) },
            wgpu::ConstantEntry{ .key = "materialLightCount", .value = static_cast<double>(uniforms.maps[3]) },
            wgpu::ConstantEntry{ .key = "materialVirtualMaps", .value = static_cast<double>(uniforms.virtualMaps[0]) },
            wgpu::ConstantEntry{ .key = "materialEclipses", .value = static_cast<double>(eclipses) },
            wgpu::ConstantEntry{ .key = "materialRings", .value = static_cast<double>(rings) },
            wgpu::ConstantEntry{ .key = "materialSpecular", .value = static_cast<double>(specular) },
            wgpu::ConstantEntry{ .key = "materialLunar", .value = static_cast<double>(lunar) },
            wgpu::ConstantEntry{ .key = "materialPrimaryEclipses", .value = static_cast<double>(primaryEclipses) },
            wgpu::ConstantEntry{ .key = "materialOtherEclipses", .value = static_cast<double>(otherEclipses) },
        };
        fragmentConstants.insert(fragmentConstants.end(), scattering.constants.begin(), scattering.constants.end());
        auto pipeline = createPipeline(m_options, vertexConstants, fragmentConstants);
        if (!m_context.healthy())
        {
            error = "Could not specialize the WebGPU mesh material pipeline.";
            return false;
        }
        found = m_materialPipelines.emplace(materialKey, std::move(pipeline)).first;
    }
    const auto& pipeline = found->second;
    auto buffer = uploadUniforms(m_context, std::as_bytes(std::span(&uniforms, 1)), error);
    if (buffer.buffer == nullptr)
        return false;
    if (buffer.offset > std::numeric_limits<std::uint32_t>::max())
    {
        error = "WebGPU mesh uniform offset exceeds the dynamic binding limit.";
        return false;
    }
    std::array<wgpu::BindGroupEntry, 22> entries{};
    entries[0].binding = 0;
    entries[0].buffer = buffer.buffer;
    entries[0].size = sizeof(Uniforms);
    entries[1].binding = 1;
    entries[1].textureView = texture.arrayView();
    entries[2].binding = 2;
    entries[2].sampler = texture.sampler();
    const std::array<const Texture2D*, 6> textures{
        maps == nullptr ? nullptr : maps->normal,
        maps == nullptr ? nullptr : maps->specular,
        maps == nullptr ? nullptr : maps->emissive,
        maps == nullptr ? nullptr : maps->overlay,
        maps == nullptr ? nullptr : maps->cloudShadow,
        maps == nullptr ? nullptr : maps->ringShadow,
    };
    for (std::size_t i = 0; i < textures.size(); ++i)
    {
        entries[i + 3].binding = static_cast<std::uint32_t>(i + 3);
        entries[i + 3].textureView = textures[i] == nullptr ? texture.arrayView() : textures[i]->arrayView();
    }
    entries[9].binding = 9;
    entries[9].sampler = maps != nullptr && maps->ringShadow != nullptr
        ? maps->ringShadow->sampler() : texture.sampler();
    const std::array<const Texture2D*, 6> virtualTextures{
        &texture, textures[0], textures[1], textures[2], textures[3], textures[4],
    };
    for (std::size_t index = 0; index < virtualTextures.size(); ++index)
    {
        entries[index + 10].binding = static_cast<std::uint32_t>(index + 10);
        const auto* image = virtualTextures[index];
        entries[index + 10].buffer = image != nullptr && image->virtualMapping() != nullptr
            ? image->virtualMapping() : m_emptyVirtualMapping;
    }
    for (std::size_t index = 0; index < 5; ++index)
    {
        entries[index + 16].binding = static_cast<std::uint32_t>(index + 16);
        entries[index + 16].sampler = textures[index] != nullptr ? textures[index]->sampler() : texture.sampler();
    }
    entries[21].binding = 21;
    entries[21].buffer = maps != nullptr && maps->ringShadow != nullptr &&
        maps->ringShadow->virtualMapping() != nullptr ? maps->ringShadow->virtualMapping() : m_emptyVirtualMapping;
    std::array<const void*, 22> resources{};
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        if (entries[i].buffer != nullptr)
            resources[i] = entries[i].buffer.Get();
        else if (entries[i].textureView != nullptr)
            resources[i] = entries[i].textureView.Get();
        else
            resources[i] = entries[i].sampler.Get();
    }
    if (m_bindGroup == nullptr || resources != m_bindGroupResources)
    {
        wgpu::BindGroupDescriptor descriptor;
        descriptor.layout = m_bindGroupLayout;
        descriptor.entryCount = entries.size();
        descriptor.entries = entries.data();
        m_bindGroup = m_context.device().CreateBindGroup(&descriptor);
        m_bindGroupResources = resources;
    }
    pass.SetPipeline(pipeline);
    auto dynamicOffset = static_cast<std::uint32_t>(buffer.offset);
    pass.SetBindGroup(0, m_bindGroup, 1, &dynamicOffset);
    if (range.has_value())
        mesh.draw(pass, *range);
    else
        mesh.draw(pass);
    if (!m_context.healthy())
    {
        error = "WebGPU reported an error while drawing a lit mesh.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
