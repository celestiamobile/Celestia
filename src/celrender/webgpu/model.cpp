// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "model.h"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include <celengine/texmanager.h>
#include <celmodel/material.h>
#include <celmodel/model.h>
#include <celutil/filetype.h>

#include "engineuploads.h"
#include "context.h"
#include "rendertarget.h"
#include "texture.h"
#include "texturecache.h"

namespace celestia::render::webgpu
{

struct Model::Impl
{
    struct UploadedMesh
    {
        std::unique_ptr<Mesh> mesh;
        std::vector<MeshPart> parts;
        LitMeshPipeline::Parameters::Lighting lighting;
    };

    explicit Impl(Context& value) : context(value) {}
    Context& context;
    std::vector<UploadedMesh> meshes;
    std::vector<cmod::Material> materials;
    std::array<std::unique_ptr<LitMeshPipeline>, 8> pipelines;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

Model::Model(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
Model::~Model() = default;

std::unique_ptr<Model>
Model::create(Context& context, const cmod::Model& source, std::string& error)
{
    error.clear();
    auto model = std::unique_ptr<Model>(new Model(context));
    auto& impl = *model->m_impl;
    for (unsigned int i = 0; i < source.getMaterialCount(); ++i)
        impl.materials.push_back(*source.getMaterial(i));
    for (unsigned int i = 0; i < source.getMeshCount(); ++i)
    {
        const auto& mesh = *source.getMesh(i);
        bool hasIndices = false;
        bool hasLines = false;
        bool hasTriangles = false;
        for (unsigned int group = 0; group < mesh.getGroupCount(); ++group)
        {
            hasIndices |= !mesh.getGroup(group)->indices.empty();
            if (mesh.getGroup(group)->indices.empty())
                continue;
            auto primitive = mesh.getGroup(group)->prim;
            bool line = primitive == cmod::PrimitiveGroupType::LineList || primitive == cmod::PrimitiveGroupType::LineStrip;
            hasLines |= line;
            hasTriangles |= !line;
        }
        if (mesh.getVertexCount() == 0 || !hasIndices)
            continue;
        for (auto topology : { wgpu::PrimitiveTopology::TriangleList, wgpu::PrimitiveTopology::LineList })
        {
            if (topology == wgpu::PrimitiveTopology::TriangleList ? !hasTriangles : !hasLines)
                continue;
            Impl::UploadedMesh uploaded;
            uploaded.mesh = uploadModelMesh(context, mesh, topology, uploaded.parts, error);
            if (uploaded.mesh == nullptr)
            {
                error = "Model mesh " + std::to_string(i) + ": " + error;
                return nullptr;
            }
            const auto& description = mesh.getVertexDescription();
            using Lighting = LitMeshPipeline::Parameters::Lighting;
            uploaded.lighting = description.getAttribute(cmod::VertexAttributeSemantic::Normal)
                .format != cmod::VertexAttributeFormat::InvalidFormat ? Lighting::Surface :
                description.getAttribute(cmod::VertexAttributeSemantic::Color0)
                .format != cmod::VertexAttributeFormat::InvalidFormat ? Lighting::Particle : Lighting::ParticleDiffuse;
            impl.meshes.push_back(std::move(uploaded));
        }
    }
    return model;
}

bool
Model::draw(const wgpu::RenderPassEncoder& pass, const RenderTarget& target, TextureCache& cache,
             const engine::TexturePaths& paths, const LitMeshPipeline::Parameters& base,
             bool translucentPass, std::string& error, const Texture2D* ringShadow,
             const cmod::Material* linearMaterialOverride)
{
    error.clear();
    auto& impl = *m_impl;
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        for (auto& pipeline : impl.pipelines)
            pipeline.reset();
        impl.samples = target.samples();
        impl.format = target.format();
    }
    const cmod::Material defaultMaterial;
    for (const auto& mesh : impl.meshes)
    {
        for (const auto& part : mesh.parts)
        {
            const auto& material = linearMaterialOverride != nullptr ? *linearMaterialOverride :
                part.materialIndex < impl.materials.size() ? impl.materials[part.materialIndex] : defaultMaterial;
            const auto* diffuse = cache.find(paths,
                part.textureCoordinates ? material.getMap(cmod::TextureSemantic::DiffuseMap) : util::TextureHandle::Invalid,
                                             false, error);
            if (diffuse == nullptr)
                return false;
            bool translucent = material.opacity < 1.0f || diffuse->hasAlpha() ||
                               material.blend != cmod::BlendMode::NormalBlend;
            if (translucentPass != translucent)
                continue;
            LitMeshPipeline::Options options;
            options.samples = target.samples();
            options.colorFormat = target.format();
            options.cullMode = wgpu::CullMode::Back;
            options.depthWrite = !translucent;
            options.topology = mesh.mesh->topology();
            using Blend = LitMeshPipeline::Options::Blend;
            switch (material.blend)
            {
            case cmod::BlendMode::NormalBlend: options.blend = translucent ? Blend::Alpha : Blend::Opaque; break;
            case cmod::BlendMode::AdditiveBlend: options.blend = Blend::Additive; break;
            case cmod::BlendMode::PremultipliedAlphaBlend: options.blend = Blend::Premultiplied; break;
            default:
                error = "Unsupported WebGPU model blend mode.";
                return false;
            }
            auto pipelineIndex = static_cast<std::size_t>(options.blend) * 2 +
                                 (options.topology == wgpu::PrimitiveTopology::LineList ? 1 : 0);
            auto& pipeline = impl.pipelines[pipelineIndex];
            if (pipeline == nullptr)
            {
                auto created = std::make_unique<LitMeshPipeline>(impl.context);
                if (!created->initialize(options, error))
                    return false;
                pipeline = std::move(created);
            }
            auto parameters = base;
            parameters.raster[0] = static_cast<float>(target.width());
            parameters.raster[1] = static_cast<float>(target.height());
            const bool linearize = impl.context.linearRendering() && linearMaterialOverride == nullptr;
            const auto color = material.diffuse.linearize(linearize);
            const auto specular = material.specular.linearize(linearize);
            const auto emissive = material.emissive.linearize(linearize);
            parameters.diffuseColor = { color.red(), color.green(), color.blue(), material.opacity };
            parameters.specularColor = { specular.red(), specular.green(), specular.blue() };
            parameters.specularPower = material.specularPower;
            parameters.emissiveColor = { emissive.red(), emissive.green(), emissive.blue() };
            bool unlit = base.lighting == LitMeshPipeline::Parameters::Lighting::Unlit;
            if (!unlit && mesh.lighting != LitMeshPipeline::Parameters::Lighting::Surface)
            {
                parameters.lighting = mesh.lighting;
                parameters.specularColor = { 0, 0, 0 };
                parameters.lunarLambert = 0;
            }
            LitMeshPipeline::Maps maps;
            maps.ringShadow = ringShadow;
            auto findMap = [&](cmod::TextureSemantic semantic, const Texture2D*& result)
            {
                auto handle = material.getMap(semantic);
                if (handle == util::TextureHandle::Invalid)
                    return true;
                result = cache.find(paths, handle, false, error);
                if (result == nullptr)
                    return false;
                if (result->pending())
                    result = nullptr;
                return true;
            };
            if (!unlit && (!findMap(cmod::TextureSemantic::NormalMap, maps.normal) ||
                !findMap(cmod::TextureSemantic::SpecularMap, maps.specular) ||
                !findMap(cmod::TextureSemantic::EmissiveMap, maps.emissive)))
                return false;
            if (maps.normal != nullptr)
                maps.normalInAlphaGreen = maps.normal->normalInAlphaGreen();
            maps.specularInDiffuseAlpha = !unlit &&
                mesh.lighting == LitMeshPipeline::Parameters::Lighting::Surface &&
                material.specular != cmod::Color(0, 0, 0) && maps.specular == nullptr &&
                part.textureCoordinates &&
                material.getMap(cmod::TextureSemantic::DiffuseMap) != util::TextureHandle::Invalid;
            if (maps.emissive != nullptr && parameters.emissiveColor == std::array<float, 3>{ 0, 0, 0 })
                parameters.emissiveColor = { 1, 1, 1 };
            for (const auto* texture : { diffuse, maps.normal, maps.specular, maps.emissive })
                if (texture != nullptr && !cache.prepareRegion(*texture, part.textureBounds,
                    target.width(), target.height(), error))
                    return false;
            if (!pipeline->draw(pass, *mesh.mesh, *diffuse, parameters, error,
                                 Mesh::Range{ part.firstIndex, part.indexCount }, &maps))
                return false;
        }
    }
    return true;
}

} // namespace celestia::render::webgpu
