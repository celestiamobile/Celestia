// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainrenderer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

#include <celutil/logger.h>
#include "body.h"
#include "lodspheremesh.h"
#include "render.h"
#include "renderinfo.h"
#include "resourcesystem.h"
#include "shadermanager.h"
#include "surface.h"
#include "surfaceparams.h"
#include "surfaceregions.h"
#include "terrain.h"
#include "texmanager.h"

namespace celestia::engine
{
namespace
{
constexpr int Grid = TerrainLOD::Grid;
static_assert(Grid == 16); // gl_VertexID decoding in terrain.glsl
constexpr int IndexCount = 6 * Grid * Grid;
constexpr int GridPoints = (Grid + 1) * (Grid + 1);

struct HorizonParams
{
    Eigen::Vector4f direction, axes, range, tile, parent, survey;
    Eigen::Vector4i pages;
};
static_assert(sizeof(HorizonParams) == 112);

struct TerrainDepth
{
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> model;
    Eigen::Vector4f axes, eye, range, tile, parent, survey;
    Eigen::Vector4i pages;
};
static_assert(sizeof(TerrainDepth) == 176);

int tileLevel(const Texture& texture, int lod)
{
    unsigned int rows = std::max({1, texture.getUTileCount(lod) / 2, texture.getVTileCount(lod)});
    return static_cast<int>(std::bit_width(rows)) - 1;
}
}

const Surface*
terrainSurface(const Body& body, std::string_view name)
{
    const auto* surface = name.empty() ? nullptr : GetBodyFeaturesManager()->getAlternateSurface(&body, name);
    if (!surface)
        surface = &body.getSurface();
    return surface->heightTexture != util::TextureHandle::Invalid ? surface : nullptr;
}

float
terrainInnerRadius(const Surface& surface, const Eigen::Vector3f& scale)
{
    float low = surface.heightMinElevation;
    if (low <= -scale.minCoeff())
        return 1.0f;
    return 1.0f + low / (low < 0.0f ? scale.minCoeff() : scale.maxCoeff());
}

TerrainClearance
terrainClearance(TextureManager& manager, const Surface* terrain, const Eigen::Vector3f& axes,
                 const Eigen::Vector3f& eye, float target)
{
    float minAxis = axes.minCoeff();
    if (minAxis <= 0.0f)
        return {};

    Eigen::Vector3f scaled = eye.cwiseQuotient(axes);
    float distance = scaled.norm();
    float margin = axes.maxCoeff() * 2.0e-6f;
    float altitude = (distance - 1.0f) * minAxis - margin;
    if (!terrain)
        return {std::max(0.0f, altitude), distance};

    const Surface& surface = *terrain;
    float high = std::max(0.0f, surface.heightMaxElevation);
    float gap = std::max(0.0f, altitude - high);
    if (altitude <= surface.heightMinElevation || gap >= target || surface.heightMinElevation <= -minAxis)
        return {gap, distance};

    auto* map = dynamic_cast<TerrainTexture*>(manager.find(surface.heightTexture));
    if (map)
    {
        float local = map->tiles
            ? map->tiles->clearance(map->bounds, scaled / distance, distance, axes, surface.heightMinElevation,
                                    surface.heightMaxElevation, target)
            : map->bounds.clearance(scaled / distance, distance, axes, surface.heightMinElevation,
                                    surface.heightMaxElevation, target);
        gap = std::max(gap, local - margin);
    }
    return {gap, distance};
}

TerrainRenderer*
TerrainRenderer::prepare(std::unique_ptr<TerrainRenderer>& renderer, TextureManager& manager,
                         const ResourceSystem& system, const Observer& observer,
                         const Surface& surface, const RenderInfo& ri, const Eigen::Vector3f& scale, float pixel,
                         const Eigen::Vector3f& position, int viewportSpan, bool orthographic)
{
    if (scale.minCoeff() <= 0.0f || surface.heightMinElevation <= -scale.minCoeff() || pixel <= 0.0f)
        return nullptr;
    float radius = scale.maxCoeff();
    float low = surface.heightMinElevation / radius;
    float high = surface.heightMaxElevation / radius;
    float projected = std::max(std::abs(low), std::abs(high)) * ri.pixWidth;
    // At grazing angles even sub-texel relief can cast a long shadow.
    if (!orthographic && !surface.regionalMaterials && projected < 0.125f)
        return nullptr;

    auto* map = dynamic_cast<TerrainTexture*>(manager.find(surface.heightTexture));
    if (!map || (!orthographic && projected < 0.25f &&
                 (!surface.regionalMaterials || (!map->materials[0] && !map->materials[1]))))
        return nullptr;

    // Reserve space for all base tiles before adaptive refinement. A virtual
    // texture can always fall back to a coarser resident ancestor after this.
    for (auto* texture : {ri.baseTex, ri.bumpTex, ri.glossTex, ri.nightTex, ri.emissiveTex, ri.overlayTex})
    {
        if (texture && (tileLevel(*texture, 0) > 4 ||
            !std::has_single_bit(static_cast<unsigned>(texture->getUTileCount(0))) ||
            !std::has_single_bit(static_cast<unsigned>(texture->getVTileCount(0)))))
        {
            if (!map->warnedMaterial)
            {
                util::GetLogger()->warn("Terrain requires power-of-two material grids up to 32x16 at level zero.\n");
                map->warnedMaterial = true;
            }
            return nullptr;
        }
    }
    if (!renderer)
        renderer = std::make_unique<TerrainRenderer>();
    renderer->historyObserver = &observer;
    renderer->historySurface = &surface;
    renderer->displayFrame = system.firstViewFrame();
    renderer->previousFrame = system.previousViewFrame();
    renderer->heightMap = map;
    renderer->eye = position;
    renderer->axes = scale / radius;
    // Shadow geometry resolves map texels; shared height residency follows the camera.
    renderer->pixelSize = orthographic ? 1.0f / ri.pixWidth : pixel;
    renderer->orthographic = orthographic;
    renderer->viewportSpan = viewportSpan;
    // The eye can be inside the bounding sphere but well above an oblate
    // surface. Bound the gap to the highest terrain in ellipsoid space.
    float minAxis = renderer->axes.minCoeff();
    float outer = 1.0f + std::max(high, high / minAxis);
    float distance = minAxis * (position.norm() - outer);
    renderer->pixWidth = 1.0f / (std::max(distance, 1.0e-6f) * pixel);
    renderer->low = low;
    renderer->high = high;
    return renderer.get();
}

void
TerrainRenderer::initIndices(gpu::Device& device)
{
    std::array<std::uint16_t, IndexCount> elements;
    auto it = elements.begin();
    for (int y = 0; y < Grid; ++y)
    {
        for (int x = 0; x < Grid; ++x)
        {
            int a = y * (Grid + 1) + x;
            int b = a + Grid + 1;
            for (int i : {a, b, a + 1, a + 1, b, b + 1})
                *it++ = static_cast<std::uint16_t>(i);
        }
    }
    indices = device.createCheckedBuffer(gpu::Buffer::Type::Index, sizeof(elements), gpu::Buffer::Usage::Static);
    if (indices)
        indices->setSubData(0, std::as_bytes(std::span{elements}));
}

TerrainRenderer::Stream&
TerrainRenderer::instanceStream(gpu::Device& device, std::size_t index, bool preallocate)
{
    if (index == streams.size())
    {
        if (streams.empty())
            initIndices(device);
        auto& [vao, buffer] = streams.emplace_back();
        if (indices)
            buffer = preallocate ? device.createCheckedBuffer(gpu::Buffer::Type::Vertex, TerrainLOD::MaxLeaves * sizeof(Instance),
                                                              gpu::Buffer::Usage::Stream)
                                 : device.createBuffer(gpu::Buffer::Type::Vertex);
        if (buffer)
        {
            vao = device.createVertexObject(gpu::VertexObject::Primitive::Triangles);
            vao.setCount(IndexCount);
            vao.setIndexBuffer(indices, 0, gpu::VertexObject::IndexType::UnsignedShort);
            vao.addInstanceBuffer(buffer, 0, 4, gpu::VertexObject::DataType::Float, false, sizeof(Instance));
        }
    }
    return streams[index];
}

TerrainRenderer::Instance
TerrainRenderer::patchInstance(const TerrainPatch& patch)
{
    float size = 1.0f / static_cast<float>(1 << patch.level);
    // Four stitch bits plus five three-bit weights fit exactly in a float.
    return {patch.x * size * 0.5f, patch.y * size, size / Grid,
            static_cast<float>(patch.stitch | (patch.morph << 4))};
}

TerrainMaterialUsage
TerrainRenderer::materialUsage() const
{
    const auto& maps = heightMap->materials;
    return {maps[0] != nullptr, maps[1] != nullptr, maps[2] != nullptr,
            heightMap->tiles && heightMap->tiles->regionalHeights(), heightMap->tiles != nullptr};
}

Texture*
TerrainRenderer::groundAlbedo(TextureManager& manager) const
{
    if (historySurface->groundAlbedoTexture == util::TextureHandle::Invalid)
        return nullptr;
    auto* texture = manager.find(historySurface->groundAlbedoTexture);
    // Every geometry patch must fit a base albedo tile without forcing subdivision.
    if (texture && ((texture->getUTileCount(0) != 1 && texture->getUTileCount(0) != 2) ||
                    texture->getVTileCount(0) != 1))
    {
        if (!heightMap->warnedMaterial)
        {
            util::GetLogger()->warn("Ignoring GroundAlbedoMap: expected a 1x1 or 2x1 base grid.\n");
            heightMap->warnedMaterial = true;
        }
        return nullptr;
    }
    return texture;
}

bool
TerrainRenderer::prepareHorizons(gpu::Device& device, ShaderManager& manager, bool streamed, const Eigen::Vector3f& light)
{
    auto& pipeline = shadowPipelines[streamed];
    if (!shadowAttempted[streamed])
    {
        shadowAttempted[streamed] = true;
        if (!device.supportsCompute() || !device.storageBufferOffsetAlignment())
            return false;
        using Access = gpu::ComputeBufferBinding::Access;
        constexpr gpu::ComputeBufferBinding buffers[]{
            {0, Access::Uniform, sizeof(HorizonParams)}, {1, Access::ReadOnly, sizeof(Instance)},
        };
        constexpr gpu::ComputeTextureBinding glMaps[]{{8, 21}, {9, 22}, {11, 23}};
        constexpr gpu::ComputeTextureBinding dawnMaps[]{{21, 22}, {23, 24}, {25, 26}};
        const auto source = manager.terrainCompute(streamed);
        pipeline = device.createComputePipeline({source, buffers, device.requiresExplicitPasses() ? dawnMaps : glMaps, 2});
        if (pipeline && !heightSampler)
            heightSampler = device.createSampler({ .mipFilter = gpu::Sampler::MipFilter::None });
    }
    if (!pipeline || !heightSampler || !heightSampler->isValid())
        return false;
    if (nextHorizon == horizons.size())
    {
        auto& output = horizons.emplace_back();
        output.patches = device.createStorageBuffer(TerrainLOD::MaxLeaves * sizeof(Instance));
        output.params = device.createCheckedBuffer(gpu::Buffer::Type::Uniform, sizeof(HorizonParams), gpu::Buffer::Usage::Stream);
        output.texture = device.createStorageTexture(GridPoints, TerrainLOD::MaxLeaves, {});
    }
    const auto& output = horizons[nextHorizon];
    shadowPipeline = pipeline.get();
    shadowLight = light;
    return output.patches && output.params && output.texture;
}

TerrainView
TerrainRenderer::terrainView(const math::Frustum& frustum, int minLevel, int maxLevel, bool shadows) const
{
    TerrainView view{heightMap->bounds, frustum, eye, pixelSize, low, high,
                     minLevel, axes.minCoeff(), {}, maxLevel, shadows};
    view.displayFrame = displayFrame;
    view.previousFrame = previousFrame;
    view.orthographic = orthographic;
    if (heightMap->tiles)
        view.detail = heightMap->tiles->window(pixWidth, view, viewportSpan);
    return view;
}

void
TerrainRenderer::requestDetail(const math::Frustum& frustum)
{
    if (!heightMap->tiles)
        return;
    // Reserve the camera's window before the light requests shared height pages.
    auto view = terrainView(frustum, 0, 0, !util::is_set(historySurface->appearanceFlags, Surface::Flags::Emissive));
    if (view.detail.level > 0)
        heightMap->tiles->selectWindow(view, historyObserver, historySurface);
}

bool
TerrainRenderer::renderDepth(gpu::RenderPassEncoder& pass, Renderer& renderer, const math::Frustum& frustum,
                             const Eigen::Matrix4f& model)
{
    auto& device = renderer.device();
    auto* program = renderer.getShaderManager().getShader(StaticShader::TerrainDepth);
    if (!program)
        return false;

    // Each light crop has its own renderer and is submitted before the next map.
    auto& [vao, buffer] = instanceStream(device, 0, true);
    if (!buffer)
        return false;
    const bool transparent = renderer.getTransparentBackground();
    auto& pipeline = depthPipelines[transparent];
    if (!depthAttempted[transparent])
    {
        depthAttempted[transparent] = true;
        pipeline = device.createRenderPipeline({program->shaderProgram(), vao.layout(), pass.targetLayout(),
                                                {.depthTest = true, .depthMask = true}, transparent});
        if (pipeline && !depthParams)
            depthParams = device.createCheckedBuffer(gpu::Buffer::Type::Uniform, sizeof(TerrainDepth), gpu::Buffer::Usage::Stream);
        if (pipeline && !heightSampler)
            heightSampler = device.createSampler({ .mipFilter = gpu::Sampler::MipFilter::None });
    }
    if (!pipeline || !depthParams || !heightSampler || !heightSampler->isValid())
        return false;

    auto view = terrainView(frustum, 0, 0, false);
    TerrainTiles::Bindings atlas;
    if (view.detail.level > 0)
        atlas = heightMap->tiles->select(view, false, historyObserver, historySurface);
    const auto& patches = lod.select(view, historyObserver, historySurface);
    if (patches.empty())
        return true;
    instances.clear();
    for (const auto& patch : patches)
        instances.push_back(patchInstance(patch));
    buffer->setSubData(0, std::as_bytes(std::span{instances}));

    TerrainDepth params;
    params.model = model;
    params.axes << axes, -1.0f;
    params.eye << eye, 0.0f;
    params.range << low, high - low, heightMap->levels, float(heightMap->wide);
    params.tile = atlas.tile;
    params.parent = atlas.parentTile;
    params.survey << atlas.survey.offset, atlas.survey.scale, atlas.fade, float(atlas.wide);
    params.pages << atlas.pages, atlas.parentPages, 0, 0;
    depthParams->setSubData(0, std::as_bytes(std::span{&params, 1}));
    const auto* base = heightMap->getTile(0, 0, 0).texture;
    auto bind = [&](unsigned int unit, const gpu::DataTexture* map)
    {
        const auto slot = (device.requiresExplicitPasses() ? SurfaceParams::HeightSlot : 1u) + unit * 2;
        return map ? pass.setDataTexture(slot, *map) : pass.setTexture(slot, *base, *heightSampler);
    };
    return base && program->bindPipeline(pass, *pipeline) && pass.setUniformBuffer(0, *depthParams) &&
           bind(0, nullptr) && bind(1, atlas.detail) && bind(2, atlas.parent) &&
           pass.draw(vao, static_cast<int>(instances.size()));
}

void
TerrainRenderer::render(gpu::Device& device, const math::Frustum& frustum, std::span<Texture* const> textures,
                        CelestiaGLProgram& program, std::size_t groundIndex, LODSphereMesh& sphere,
                        LODSphereMesh::Surface& target)
{
    auto* params = target.params;
    constexpr auto capacity = LODSphereMesh::MAX_SPHERE_MESH_TEXTURES + 3;
    std::array<int, capacity> levels{};
    std::array<bool, capacity> nearTransition{};
    std::array<Texture*, capacity> maps{};
    std::copy(textures.begin(), textures.end(), maps.begin());
    for (std::size_t i = 0; i < heightMap->materials.size(); ++i)
        if (program.hasRegionMap(i))
            maps[textures.size() + i] = heightMap->materials[i].get();
    int minLevel = 0;
    int maxLevel = 0;
    int albedoLevel = 0;
    bool tiled = false;
    for (std::size_t i = 0; i < maps.size(); ++i)
    {
        if (!maps[i])
            continue;
        auto& texture = *maps[i];
        texture.beginUsage();
        if (texture.getLODCount() > 1)
        {
            float lod = std::log2(4 * pixWidth / texture.getWidth());
            levels[i] = std::clamp(static_cast<int>(lod), 0, texture.getLODCount() - 1);
            nearTransition[i] = lod < levels[i] + 0.5f;
        }
        if (i < textures.size())
        {
            minLevel = std::max(minLevel, tileLevel(texture, 0));
            auto& level = i == groundIndex ? albedoLevel : maxLevel;
            level = std::max(level, tileLevel(texture, levels[i]));
        }
        tiled |= texture.getUTileCount(levels[i]) > 1 || texture.getVTileCount(levels[i]) > 1;
    }

    // Even a stitched edge spans at most two grid steps. Keep each triangle
    // inside one clearance cell, including when the refinement budget runs out.
    const float maxHeight = std::max(0.0f, high);
    if (!heightMap->tiles && (eye.norm() - 1.0f) * axes.minCoeff() <
        maxHeight + 2.0f * (1.0f + maxHeight) * TerrainNearFraction + 4.0e-6f)
        minLevel = std::max(minLevel, TerrainBounds::ClearanceLevel - 3);

    auto view = terrainView(frustum, minLevel, maxLevel, program.hasSelfShadows());
    TerrainTiles::Bindings atlas;
    const bool streaming = view.detail.level > 0;
    if (streaming)
        atlas = heightMap->tiles->select(view, program.derivesTerrainNormals(), historyObserver, historySurface);
    if (!params)
    {
        program.heightTile = atlas.tile;
        if (atlas.tile.z() > 0.0f)
        {
            program.heightWindowFade = atlas.fade;
            program.heightPages = atlas.pages;
            program.intParam("wideDetail") = atlas.wide ? 1 : 0;
            program.vec2Param("surveyRange") = Eigen::Vector2f(atlas.survey.offset, atlas.survey.scale);
            program.vec4Param("heightParent") = atlas.parentTile;
            if (atlas.parent)
                program.intParam("heightParentPages") = atlas.parentPages;
        }
    }
    if (program.regionalBase.isValid() && heightMap->tiles)
    {
        auto coverage = heightMap->tiles->coverageFor(view);
        program.regionalBase = coverage.base;
        program.intParam("baseColumns") = coverage.columns;
        program.intParam("regionalPages") = coverage.pages;
        program.intParam("regionalParent") = coverage.parent;
    }
    bool hasRegions = false;
    for (std::size_t i = 0; i < heightMap->materials.size(); ++i)
        if (auto* texture = maps[textures.size() + i])
        {
            hasRegions = true;
            view.materials[i] = heightMap->materials[i]->regions();
            view.regional.nodes |= view.materials[i]->requiredSplits().nodes;
            view.regionalLevels[i] = tileLevel(*texture, levels[textures.size() + i]);
        }
    const auto& patches = lod.select(view, historyObserver, historySurface);
    // The whole-body bounce map only affects draw grouping.
    maxLevel = std::max(maxLevel, albedoLevel);
    instances.clear();
    draws.clear();
    for (const auto& patch : patches)
    {
        Instance instance = patchInstance(patch);
        if (!tiled)
        {
            instances.push_back(instance);
            continue;
        }
        int regional = hasRegions ? view.regionalLevel(patch.level, patch.x, patch.y) : -1;
        int level = std::min(patch.level, std::max(maxLevel, regional));
        int shift = patch.level - level;
        draws.push_back({{level, patch.x >> shift, patch.y >> shift, regional >= 0}, instance});
    }
    if (tiled)
    {
        std::sort(draws.begin(), draws.end(), [](const auto& a, const auto& b) { return a.tile < b.tile; });
        for (const auto& draw : draws)
            instances.push_back(draw.instance);
    }

    if (instances.empty())
        target.result = SurfaceDraw::Culled;
    const auto stream = params && !instances.empty() ? nextStream++ : 0;
    if (!instances.empty() && instanceStream(device, stream, params != nullptr).buffer)
    {
        auto& [vao, buffer] = streams[stream];
        const auto data = std::as_bytes(std::span{instances});
        const auto* base = heightMap->getTile(0, 0, 0).texture;
        const gpu::DataTexture* clearance = nullptr;
        if (program.storedHorizons() && base)
        {
            auto& output = horizons[nextHorizon];
            HorizonParams inputs;
            inputs.direction << shadowLight, 0.0f;
            inputs.axes << axes, 0.0f;
            inputs.range << low, high - low, heightMap->levels, float(heightMap->wide);
            inputs.tile = atlas.tile;
            inputs.parent = atlas.parentTile;
            inputs.survey << atlas.survey.offset, atlas.survey.scale, atlas.fade, float(atlas.wide);
            inputs.pages << atlas.pages, atlas.parentPages, 0, 0;
            output.params->setSubData(0, std::as_bytes(std::span{&inputs, 1}));
            output.patches->setSubData(0, data);
            const gpu::ComputeBuffer buffers[]{{*output.params, 0, sizeof(inputs)}, {*output.patches, 0, data.size()}};
            const gpu::ComputeTexture image{*base, *heightSampler};
            const gpu::ComputeTexture heights[]{image, atlas.detail ? gpu::ComputeTexture(*atlas.detail) : image,
                                                atlas.parent ? gpu::ComputeTexture(*atlas.parent) : image};
            const gpu::ComputeDispatch work{{(GridPoints + 63) / 64, static_cast<unsigned int>(instances.size()), 1},
                                            buffers, heights, output.texture.get()};
            if (target.pass.prepareDraw(*shadowPipeline, work))
            {
                clearance = output.texture.get();
                if (params)
                    ++nextHorizon;
            }
        }
        if (params)
        {
            buffer->setSubData(0, data);
            if (!program.hasEclipseShadows())
                params->clearEclipses();
            params->heightRange << low, high - low, heightMap->levels, float(heightMap->wide);
            params->terrainAxes << axes, 0.0f;
            params->terrainEye << eye, 0.0f;
            params->groundTransform.setZero();
            params->cloudTransform.setZero();
            params->heightTile = atlas.tile;
            params->heightParent = atlas.parentTile;
            params->heightSurvey << atlas.survey.offset, atlas.survey.scale, atlas.fade, float(atlas.wide);
            params->heightPages << atlas.pages, atlas.parentPages, 0, 0;
            if (program.surfaceLayout() == 4)
            {
                params->regionTransforms.fill(Eigen::Vector4f::Zero());
                params->regionalBase.fill(0);
                params->regionLoaded.setZero();
                if (program.regionalSlopes())
                {
                    const auto coverage = heightMap->tiles->coverageFor(view);
                    std::copy(coverage.base.begin(), coverage.base.end(), params->regionalBase.begin());
                    params->regionLoaded.w() = static_cast<float>(coverage.columns);
                    params->heightPages.z() = coverage.pages;
                    params->heightPages.w() = coverage.parent;
                }
            }
            auto bindHeight = [&](unsigned int slot, const gpu::DataTexture* map)
            {
                return map ? target.pass.setDataTexture(slot, *map) : sphere.bindTile(target.pass, slot, base, false);
            };
            target.bound = sphere.bindSurface(target, program, vao, 0) &&
                           sphere.bindTile(target.pass, SurfaceParams::HeightSlot, base, false) &&
                           bindHeight(SurfaceParams::DetailSlot, atlas.detail) &&
                           bindHeight(SurfaceParams::ParentSlot, atlas.parent);
            if (target.bound && program.storedHorizons())
                target.bound = bindHeight(SurfaceParams::HorizonSlot, clearance);
            // WebGPU requires bindings even for channels masked out by regionLoaded.
            if (target.bound && program.regionalSlopes() && !heightMap->materials[1])
                target.bound = sphere.bindTile(target.pass, SurfaceParams::RegionSlot + 2, base, false);
        }
        else
        {
            buffer->setData(data, gpu::Buffer::Usage::Stream);
            if (clearance)
                clearance->bind(13);
            if (atlas.parent)
                atlas.parent->bind(11);
            if (!streaming)
                heightMap->bind(9);
            else if (atlas.detail)
                atlas.detail->bind(9);
            else
                gpu::TextureSlot(9).clear2D();
            heightMap->bind(8);
            program.heightRange = Eigen::Vector2f(low, high - low);
            program.wideHeights = heightMap->wide ? 1 : 0;
            program.heightLevels = heightMap->levels;
            program.terrainAxes = axes;
            program.terrainEye = eye;
        }

        for (std::size_t start = 0; start < instances.size() && (!params || target.bound);)
        {
            Tile tile = tiled ? draws[start].tile : Tile{};
            std::size_t end = tiled ? start + 1 : instances.size();
            while (end < draws.size() && draws[end].tile == tile)
                ++end;
            Eigen::Vector3f loaded = Eigen::Vector3f::Zero();
            for (std::size_t i = 0; i < maps.size(); ++i)
            {
                if (!maps[i])
                    continue;
                bool regional = i >= textures.size();
                int level = levels[i];
                Texture* selected = maps[i];
                if (regional)
                {
                    const auto channel = i - textures.size();
                    auto source = tile.regional
                        ? view.materials[channel]->selectMaterial(tile.level, tile.x, tile.y, view.regionalLevels[channel])
                        : SurfaceRegions::MaterialSelection{};
                    if (!source.texture)
                    {
                        const auto slot = SurfaceParams::RegionSlot + 2 * static_cast<unsigned int>(channel);
                        if (params && !sphere.bindTile(target.pass, slot, base, false))
                        {
                            target.bound = false;
                            break;
                        }
                        continue;
                    }
                    selected = source.texture;
                    level = source.lod;
                    if (source.resident && source.resident != selected)
                    {
                        int shift = tile.level - tileLevel(*selected, level);
                        selected->getTile(level, tile.x >> shift, tile.y >> shift);
                        selected = source.resident;
                        level = source.residentLod;
                    }
                }
                else
                {
                    while (level > 0 && tileLevel(*selected, level) > tile.level)
                        --level;
                }
                int cols = selected->getUTileCount(level);
                int rows = selected->getVTileCount(level);
                int x = tile.x / ((2 << tile.level) / cols);
                int y = tile.y / ((1 << tile.level) / rows);
                auto t = selected->getTile(level, x, y);
                if (level > 0 && !t.texture)
                    selected->getTile(0, x >> level, y >> level);
                else if (level > 0 && nearTransition[i] &&
                         (regional ? tileLevel(*selected, level) == view.regionalLevels[i - textures.size()] : level == levels[i]))
                    selected->getTile(level - 1, x >> 1, y >> 1);
                if (!params)
                    t.bind(regional ? RegionMapUnits[i - textures.size()] : static_cast<unsigned int>(i));
                // Zero scale signals missing coverage while a virtual albedo tile loads.
                if (!t.texture && i == groundIndex)
                    t.du = t.dv = 0.0f;
                if (t.texture && regional)
                    loaded[i - textures.size()] = 1.0f;
                Eigen::Vector4f transform(t.u - x * t.du, t.v - y * t.dv, cols * t.du, rows * t.dv);
                if (params)
                {
                    const bool clamp = i == groundIndex || cols > 1 || rows > 1;
                    const auto slot = regional ? SurfaceParams::RegionSlot + 2 * (i - textures.size()) : i;
                    const auto* texture = regional && !t.texture ? base : t.texture;
                    if (!sphere.bindTile(target.pass, static_cast<unsigned int>(slot), texture, clamp))
                    {
                        target.bound = false;
                        break;
                    }
                    if (regional)
                        params->regionTransforms[i - textures.size()] = transform;
                    else if (i == groundIndex)
                        params->groundTransform = transform;
                    else if (i + 1 == textures.size() && program.hasCloudMap())
                        params->cloudTransform = transform;
                    else
                        params->uv[i] = transform;
                }
                else
                {
                    (regional ? program.regionTransforms[i - textures.size()] : program.texCoordTransforms[i]) = transform;
                }
            }
            target.result = SurfaceDraw::Rejected;
            if (params)
            {
                if (!target.bound)
                    break;
                if (hasRegions)
                    params->regionLoaded.head<3>() = loaded;
                params->terrainAxes.w() = clearance ? static_cast<float>(start) : -1.0f;
                target.uniformsDirty = true;
                sphere.drawSurface(target, program, vao, static_cast<int>(end - start), static_cast<unsigned int>(start));
            }
            else
            {
                program.regionLoaded = loaded;
                if (program.storedHorizons())
                    program.horizonStart = clearance ? static_cast<int>(start) : -1;
                if (target.pass.drawBound(vao, { gpu::VertexObject::Primitive::Triangles, IndexCount, 0,
                                                 static_cast<int>(end - start), start }))
                    target.result = SurfaceDraw::Drawn;
            }
            if (target.result == SurfaceDraw::Rejected)
                break;
            start = end;
        }
    }
    for (auto* texture : maps)
        if (texture)
            texture->endUsage();
    if (!params)
        gpu::TextureSlot::restoreDefault();
}
}
