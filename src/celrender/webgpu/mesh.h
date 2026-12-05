// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include <webgpu/webgpu_cpp.h>

#include "scattering.h"

namespace celestia::render::webgpu
{

class Context;
class Texture2D;

struct MeshVertex
{
    std::array<float, 3> position;
    std::array<float, 3> normal;
    std::array<float, 2> uv;
    std::array<float, 4> color{ 1, 1, 1, 1 };
    std::array<float, 4> billboard{ 0, 0, 0, 0 };
};

class Mesh
{
public:
    struct Range
    {
        std::uint32_t firstIndex;
        std::uint32_t indexCount;
    };

    static std::unique_ptr<Mesh> create(Context&, std::span<const MeshVertex>,
                                        std::span<const std::uint32_t>, std::string& error,
                                        wgpu::PrimitiveTopology = wgpu::PrimitiveTopology::TriangleList);
    void draw(const wgpu::RenderPassEncoder&) const;
    void draw(const wgpu::RenderPassEncoder&, const Range&) const;
    bool contains(const Range&) const;
    wgpu::PrimitiveTopology topology() const { return m_topology; }

private:
    Mesh() = default;
    wgpu::Buffer m_vertices;
    wgpu::Buffer m_indices;
    std::uint32_t m_indexCount{ 0 };
    wgpu::PrimitiveTopology m_topology{ wgpu::PrimitiveTopology::TriangleList };
};

class LitMeshPipeline
{
public:
    struct Options
    {
        enum class Blend { Opaque, Alpha, Additive, Premultiplied };
        wgpu::TextureFormat colorFormat{ wgpu::TextureFormat::RGBA8Unorm };
        std::uint32_t samples{ 1 };
        wgpu::CullMode cullMode{ wgpu::CullMode::Back };
        bool alphaBlend{ false };
        Blend blend{ Blend::Opaque };
        bool depthWrite{ true };
        bool depthTest{ true };
        wgpu::PrimitiveTopology topology{ wgpu::PrimitiveTopology::TriangleList };
    };

    struct Parameters
    {
        enum class Lighting : std::uint32_t { Surface, Clouds, Rings, Star, ParticleDiffuse, Particle, Unlit };
        std::array<float, 16> clipFromModel{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        std::array<float, 16> normalFromModel{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        std::array<float, 16> viewFromModel{
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        };
        std::array<float, 3> lightDirection{ 0, 0, 1 };
        float lightApparentSize{ 0 };
        float ambientLight{ 0.0f };
        std::array<float, 3> lightColor{ 1, 1, 1 };
        std::array<float, 4> diffuseColor{ 1, 1, 1, 1 };
        std::array<float, 3> specularColor{ 0, 0, 0 };
        float specularPower{ 1.0f };
        std::array<float, 3> emissiveColor{ 0, 0, 0 };
        float lunarLambert{ 0.0f };
        bool nightMap{ false };
        Lighting lighting{ Lighting::Surface };
        std::array<float, 4> uvTransform{ 1, 1, 0, 0 };
        float cloudHorizon{ 0.0f };
        std::array<float, 2> ringRadii{ 1, 2 };
        std::array<float, 3> planetAxes{ 1, 1, 1 };
        std::array<float, 3> lightModel{ 0, 1, 0 };
        std::array<float, 3> eyeModel{ 0, 0, 3 };
        float ringHalf{ 0.0f };
        float ringSplitRadius{ 1.0f };
        ScatteringParameters atmosphere;
        float cloudShadowOffset{ 0.0f };
        EclipseShadows eclipses;
        RingShadowParameters ringShadow;
        // Viewport size, DPI scale, and world-size-to-pixel scale in normalized view units.
        std::array<float, 4> raster{ 1, 1, 1, 1 };
        std::array<AdditionalLight, 7> additionalLights;
        std::uint32_t additionalLightCount{ 0 };
    };

    struct Maps
    {
        const Texture2D* normal{ nullptr };
        const Texture2D* specular{ nullptr };
        const Texture2D* emissive{ nullptr };
        const Texture2D* overlay{ nullptr };
        const Texture2D* cloudShadow{ nullptr };
        const Texture2D* ringShadow{ nullptr };
        bool normalInAlphaGreen{ false };
        bool specularInDiffuseAlpha{ false };
    };

    explicit LitMeshPipeline(Context& context) : m_context(context) {}
    bool initialize(const Options&, std::string& error);
    bool draw(const wgpu::RenderPassEncoder&, const Mesh&, const Texture2D&,
              const Parameters&, std::string& error, std::optional<Mesh::Range> = std::nullopt,
              const Maps* = nullptr) const;

private:
    wgpu::RenderPipeline createPipeline(const Options&,
                                       std::span<const wgpu::ConstantEntry> vertexConstants,
                                       std::span<const wgpu::ConstantEntry> fragmentConstants) const;
    Context& m_context;
    Options m_options;
    wgpu::ShaderModule m_shader;
    wgpu::BindGroupLayout m_bindGroupLayout;
    wgpu::PipelineLayout m_pipelineLayout;
    mutable wgpu::BindGroup m_bindGroup;
    mutable std::array<const void*, 22> m_bindGroupResources{};
    wgpu::RenderPipeline m_pipeline;
    mutable std::unordered_map<std::uint64_t, wgpu::RenderPipeline> m_materialPipelines;
    wgpu::Buffer m_emptyVirtualMapping;
    wgpu::PrimitiveTopology m_topology{ wgpu::PrimitiveTopology::TriangleList };
};

} // namespace celestia::render::webgpu
