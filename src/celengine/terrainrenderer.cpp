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
#include "renderinfo.h"
#include "resourcesystem.h"
#include "shadermanager.h"
#include "surface.h"
#include "terrain.h"
#include "texmanager.h"

namespace celestia::engine
{
namespace
{
constexpr int Grid = TerrainLOD::Grid;
static_assert(Grid == 16); // gl_VertexID decoding in terrainshader.h
constexpr int IndexCount = 6 * Grid * Grid;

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
terrainClearance(TextureManager& manager, const Surface& surface, const Eigen::Vector3f& axes,
                 const Eigen::Vector3f& eye, float target)
{
    float minAxis = axes.minCoeff();
    if (minAxis <= 0.0f)
        return {};

    Eigen::Vector3f scaled = eye.cwiseQuotient(axes);
    float distance = scaled.norm();
    float margin = axes.maxCoeff() * 2.0e-6f;
    float altitude = (distance - 1.0f) * minAxis - margin;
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
                         const Eigen::Vector3f& position, int viewportSpan)
{
    if (scale.minCoeff() <= 0.0f || surface.heightMinElevation <= -scale.minCoeff() || pixel <= 0.0f)
        return nullptr;
    float radius = scale.maxCoeff();
    float low = surface.heightMinElevation / radius;
    float high = surface.heightMaxElevation / radius;
    float projected = std::max(std::abs(low), std::abs(high)) * ri.pixWidth;
    if (projected < 0.125f)
        return nullptr;

    auto* map = dynamic_cast<TerrainTexture*>(manager.find(surface.heightTexture));
    if (!map || projected < 0.25f)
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
    renderer->shadows = surface.heightMapShadows;
    renderer->eye = position;
    renderer->axes = scale / radius;
    renderer->pixelSize = pixel;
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

TerrainRenderer::~TerrainRenderer()
{
    if (vao != 0)
    {
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &indices);
        glDeleteBuffers(1, &buffer);
    }
}

void
TerrainRenderer::init()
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
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(elements), elements.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribDivisor(0, 1);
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

void
TerrainRenderer::render(const math::Frustum& frustum, std::span<Texture* const> textures,
                        CelestiaGLProgram& program, std::size_t groundIndex)
{
    std::array<int, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> levels{};
    std::array<bool, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> nearTransition{};
    int minLevel = 0;
    int maxLevel = 0;
    int albedoLevel = 0;
    bool tiled = false;
    for (std::size_t i = 0; i < textures.size(); ++i)
    {
        auto& texture = *textures[i];
        texture.beginUsage();
        if (texture.getLODCount() > 1)
        {
            float lod = std::log2(4 * pixWidth / texture.getWidth());
            levels[i] = std::clamp(static_cast<int>(lod), 0, texture.getLODCount() - 1);
            nearTransition[i] = lod < levels[i] + 0.5f;
        }
        if (i == groundIndex)
        {
            albedoLevel = tileLevel(texture, levels[i]);
        }
        else
        {
            minLevel = std::max(minLevel, tileLevel(texture, 0));
            maxLevel = std::max(maxLevel, tileLevel(texture, levels[i]));
        }
        tiled |= texture.getUTileCount(levels[i]) > 1 || texture.getVTileCount(levels[i]) > 1;
    }

    // Even a stitched edge spans at most two grid steps. Keep each triangle
    // inside one clearance cell, including when the refinement budget runs out.
    const float maxHeight = std::max(0.0f, high);
    if (!heightMap->tiles && (eye.norm() - 1.0f) * axes.minCoeff() <
        maxHeight + 2.0f * (1.0f + maxHeight) * TerrainNearFraction + 4.0e-6f)
        minLevel = std::max(minLevel, TerrainBounds::ClearanceLevel - 3);

    TerrainView view{heightMap->bounds, frustum, eye, pixelSize, low, high,
                     minLevel, axes.minCoeff(), {}, maxLevel, program.hasSelfShadows()};
    view.displayFrame = displayFrame;
    view.previousFrame = previousFrame;
    if (heightMap->tiles)
        view.detail = heightMap->tiles->window(pixWidth, view, viewportSpan);
    glActiveTexture(GL_TEXTURE9);
    if (view.detail.level > 0)
        heightMap->tiles->bind(view, program, historyObserver, historySurface);
    else
    {
        heightMap->bind();
        program.heightTile = Eigen::Vector4f::Zero();
    }
    const auto& patches = lod.select(view, historyObserver, historySurface);
    // Bounce affects draw grouping, never the geometry refinement budget.
    maxLevel = std::max(maxLevel, albedoLevel);
    instances.clear();
    draws.clear();
    for (const auto& patch : patches)
    {
        float size = 1.0f / static_cast<float>(1 << patch.level);
        // Four stitch bits plus five three-bit weights fit exactly in a float.
        Instance instance{patch.x * size * 0.5f, patch.y * size, size / Grid,
                          static_cast<float>(patch.stitch | (patch.morph << 4))};
        if (!tiled)
        {
            instances.push_back(instance);
            continue;
        }
        int level = std::min(patch.level, maxLevel);
        int shift = patch.level - level;
        draws.push_back({{level, patch.x >> shift, patch.y >> shift}, instance});
    }
    if (tiled)
    {
        std::sort(draws.begin(), draws.end(), [](const auto& a, const auto& b) { return a.tile < b.tile; });
        for (const auto& draw : draws)
            instances.push_back(draw.instance);
    }

    if (!instances.empty())
    {
        if (!vao)
            init();
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, instances.size() * sizeof(Instance), instances.data(), GL_STREAM_DRAW);
        glActiveTexture(GL_TEXTURE8);
        heightMap->bind();
        program.heightRange = Eigen::Vector2f(low, high - low);
        program.terrainAxes = axes;
        program.terrainEye = eye;

        for (std::size_t start = 0; start < instances.size();)
        {
            Tile tile = tiled ? draws[start].tile : Tile{};
            std::size_t end = tiled ? start + 1 : instances.size();
            while (end < draws.size() && draws[end].tile == tile)
                ++end;
            for (std::size_t i = 0; i < textures.size(); ++i)
            {
                auto& texture = *textures[i];
                int level = levels[i];
                while (level > 0 && tileLevel(texture, level) > tile.level)
                    --level;
                int cols = texture.getUTileCount(level);
                int rows = texture.getVTileCount(level);
                int x = tile.x / ((2 << tile.level) / cols);
                int y = tile.y / ((1 << tile.level) / rows);
                glActiveTexture(GL_TEXTURE0 + i);
                auto t = texture.getTile(level, x, y);
                // Starting close to the surface can skip every ancestor. Keep
                // a base fallback and warm the parent before zooming out.
                if (level > 0 && t.texID == 0)
                    texture.getTile(0, x >> level, y >> level);
                else if (level > 0 && level == levels[i] && nearTransition[i])
                    texture.getTile(level - 1, x >> 1, y >> 1);
                glBindTexture(GL_TEXTURE_2D, t.texID);
                // Zero scale signals missing coverage while a virtual albedo tile loads.
                if (!t.texID && i == groundIndex)
                    t.du = t.dv = 0.0f;
                program.texCoordTransforms[i] = Eigen::Vector4f(t.u - x * t.du, t.v - y * t.dv,
                                                               cols * t.du, rows * t.dv);
            }
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Instance),
                                  reinterpret_cast<const void*>(start * sizeof(Instance)));
            glDrawElementsInstanced(GL_TRIANGLES, IndexCount, GL_UNSIGNED_SHORT, nullptr,
                                    static_cast<GLsizei>(end - start));
            start = end;
        }
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    for (auto* texture : textures)
        texture->endUsage();
    glActiveTexture(GL_TEXTURE0);
}
}
