// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrain.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>
#include <utility>

#include <celrender/device.h>
#include <celrender/sampledtexture.h>
#include <celutil/associativearray.h>
#include <celutil/filetype.h>
#include <celutil/logger.h>
#include "body.h"
#include "surface.h"
#include "surfaceregions.h"
#include "texmanager.h"

float
BodyFeaturesManager::getMaxElevation(const Body* body) const
{
    float elevation = body->getSurface().heightMaxElevation;
    if (celestia::util::is_set(body->features, BodyFeatures::AlternateSurfaces))
    {
        for (const auto& [name, surface] : *alternateSurfaces.at(body))
            elevation = std::max(elevation, surface->heightMaxElevation);
    }
    return elevation;
}

namespace celestia::engine
{
void
readTerrain(Surface& surface, const util::AssociativeArray& data, TexturePaths& paths,
            const std::filesystem::path& path, const std::optional<std::filesystem::path>& map,
            const std::optional<std::filesystem::path>& groundMap)
{
    if (!map && !groundMap && !data.getValue("HeightMapMinElevation") && !data.getValue("HeightMapMaxElevation"))
        return;
    if (map && map->empty())
    {
        surface.heightTexture = util::TextureHandle::Invalid;
        surface.regionalMaterials = false;
        surface.heightMinElevation = surface.heightMaxElevation = 0.0f;
        surface.groundAlbedoTexture = util::TextureHandle::Invalid;
        return;
    }
    if (!map && (data.getValue("HeightMapMinElevation") || data.getValue("HeightMapMaxElevation")))
    {
        TextureInfo info;
        if (paths.getInfo(surface.heightTexture, TextureResolution::medres, info) && info.regions)
        {
            util::GetLogger()->error("Set elevation limits on each SurfaceRegion, not the composite.\n");
            return;
        }
    }

    auto elevation = [&](std::string_view key, float current)
    {
        return data.getValue(key) ? data.getLength<float>(key) : std::optional<float>(current);
    };
    auto low = elevation("HeightMapMinElevation", surface.heightMinElevation);
    auto high = elevation("HeightMapMaxElevation", surface.heightMaxElevation);
    if (!low || !high || !std::isfinite(*low) || !std::isfinite(*high) || *low >= *high)
    {
        util::GetLogger()->error("HeightMap requires finite, increasing min/max elevations.\n");
        return;
    }
    auto handle = map ? paths.getHandle(*map, path, TextureFlags::HeightMap) : surface.heightTexture;
    if (handle == util::TextureHandle::Invalid)
    {
        util::GetLogger()->error("Missing or unresolved HeightMap.\n");
        return;
    }
    surface.heightTexture = handle;
    if (map)
        surface.regionalMaterials = false;
    surface.heightMinElevation = *low;
    surface.heightMaxElevation = *high;
    if (map || (groundMap && groundMap->empty()))
        surface.groundAlbedoTexture = util::TextureHandle::Invalid;
    if (groundMap && !groundMap->empty())
    {
        auto ground = paths.getHandle(*groundMap, path, TextureFlags::LinearColorspace);
        if (ground == util::TextureHandle::Invalid)
            util::GetLogger()->error("Unresolved GroundAlbedoMap.\n");
        else
            surface.groundAlbedoTexture = ground;
    }
}

template<typename R>
static void buildBounds(const Image& image, std::vector<std::vector<R>>& levels)
{
    using Range = TerrainRange;
    const int w = image.getWidth();
    const int h = image.getHeight();
    const bool wide = image.getComponents() == 2;
    int rows = 1;
    levels.emplace_back(2);
    while (rows * 32 <= h && rows * 64 <= w && rows < 512)
    {
        rows *= 2;
        levels.emplace_back(2 * rows * rows);
    }

    // Include the bilinear footprint across edges, wrapping only longitude.
    for (int y = 0; y < rows; ++y)
    {
        for (int x = 0; x < 2 * rows; ++x)
        {
            Range range;
            const int x0 = x * w / (2 * rows) - 1;
            const int x1 = ((x + 1) * w + 2 * rows - 1) / (2 * rows);
            const int y0 = std::max(0, y * h / rows - 1);
            const int y1 = std::min(h - 1, ((y + 1) * h + rows - 1) / rows);
            for (int j = y0; j <= y1; ++j)
            {
                const auto* row = image.getPixels() + j * image.getPitch();
                for (int i = x0; i <= x1; ++i)
                {
                    int column = i < 0 ? w - 1 : i == w ? 0 : i;
                    float v = wide ? packedHeight(row + 2 * column) / 257.0f
                                   : std::to_integer<unsigned>(row[column]);
                    range.low = std::min(range.low, v);
                    range.high = std::max(range.high, v);
                }
            }
            levels.back()[y * 2 * rows + x] = range;
        }
    }
    for (int level = static_cast<int>(levels.size()) - 2; level >= 0; --level)
    {
        rows /= 2;
        for (int i = 0; i < 2 * rows * rows; ++i)
        {
            int start = 2 * i + (i / (2 * rows)) * 4 * rows;
            Range range;
            for (int offset : {0, 1, 4 * rows, 4 * rows + 1})
                range.include(levels[level + 1][start + offset]);
            levels[level][i] = range;
        }
    }
}

TerrainBounds::TerrainBounds(const Image& image)
{
    if (image.getComponents() == 2)
        buildBounds(image, wideLevels);
    else
        buildBounds(image, levels);
}

TerrainBounds::Range
TerrainBounds::at(int level, int x, int y) const
{
    int depth = std::min(level, levelCount() - 1);
    int shift = level - depth;
    int index = (y >> shift) * (2 << depth) + (x >> shift);
    if (levels.empty())
        return wideLevels[depth][index];
    return levels[depth][index];
}

float
TerrainBounds::clearance(const Eigen::Vector3f& direction, float distance, const Eigen::Vector3f& axes,
                         float low, float high, float target) const
{
    float minAxis = axes.minCoeff();
    float altitude = (distance - 1.0f) * minAxis;
    float gap = target;
    auto visit = [&](auto&& self, int level, int x, int y) -> void
    {
        if (gap <= 0.0f)
            return;
        float height = low + (high - low) * (at(level, x, y).high / 255.0f);
        float radial = altitude - (height < 0.0f ? height * minAxis / axes.maxCoeff() : height);
        if (radial >= gap)
            return;

        constexpr float pi = std::numbers::pi_v<float>;
        float span = pi / (1 << level);
        float lat = pi * 0.5f - (y + 0.5f) * span;
        float lon = (x + 0.5f) * span;
        float c = std::cos(lat);
        float cosLon = std::cos(lon);
        float sinLon = std::sin(lon);
        Eigen::Vector3f axis(c * cosLon, std::sin(lat), -c * sinLon);
        // Each cell fits in a cone about its center. Normalizing a point can
        // magnify its distance from the eye by at most 2 / |eye| in unit space.
        float chord = std::max(0.0f, (direction - axis).norm() - span * std::numbers::sqrt2_v<float> * 0.5f);
        float lateral = 0.5f * distance * minAxis * chord;
        if (lateral >= gap)
            return;
        if (level + 1 == levelCount() || level == ClearanceLevel)
        {
            // Neighboring bounding cones overlap. A high ridge in the next
            // cell must not collapse the near plane when the eye is outside
            // its longitude wedge. Both meridian planes also bound the mesh.
            float east = std::abs(direction.x() * sinLon + direction.z() * cosLon);
            float center = direction.x() * cosLon - direction.z() * sinLon;
            float outside = east * std::cos(span * 0.5f) - center * std::sin(span * 0.5f);
            gap = std::min(gap, std::max({radial, lateral, distance * minAxis * outside}));
            return;
        }
        for (int i = 0; i < 4; ++i)
            self(self, level + 1, 2 * x + i % 2, 2 * y + i / 2);
    };
    visit(visit, 0, 0, 0);
    visit(visit, 0, 1, 0);
    return gap;
}

std::unique_ptr<Image>
loadHeightImage(const std::filesystem::path& path, int expectedSide)
{
    auto image = Image::loadPixels(path, expectedSide);
    if (!image || !image->isValid() || image->isCompressed())
        return nullptr;
    image->forceLinear();
    int stride = image->getComponents();
    if (stride == 1)
        return image;
    auto channel = std::make_unique<Image>(PixelFormat::Luminance, image->getWidth(), image->getHeight());
    for (int y = 0; y < image->getHeight(); ++y)
    {
        const auto* row = image->getPixelRow(y) + image->redOffset();
        auto* dst = channel->getPixelRow(y);
        for (int x = 0; x < image->getWidth(); ++x)
            dst[x] = row[x * stride];
    }
    return channel;
}

std::unique_ptr<TerrainData>
TerrainData::load(const std::filesystem::path& path, std::shared_ptr<const SurfaceRegion> regions)
{
    std::unique_ptr<TerrainTiles> tiles;
    TerrainMaterials materials;
    std::unique_ptr<Image> image;
    float levels = 255.0f;
    // Keep streaming the body's own height map unless a region adds elevations.
    bool composite = DetermineFileType(path) != ContentType::CelestiaTexture;
    for (auto* r = regions.get(); r && !composite; r = r->previous.get())
        composite = !r->name.empty() && !r->path.empty();
    std::shared_ptr<SurfaceRegions> sources;
    std::unique_ptr<VirtualTexture> vt;
    if (regions)
    {
        sources = std::make_shared<SurfaceRegions>(std::move(regions), RegionMap::Height, path);
        if (composite && !(vt = sources->index()))
            return nullptr;
        for (unsigned i = 0; i < materials.size(); ++i)
            materials[i] = sources->material(static_cast<RegionMap>(i));
    }
    if (vt)
    {
        levels = sources->levels();
        tiles = std::make_unique<TerrainTiles>(std::move(vt), std::move(sources));
        image = tiles->loadBase();
    }
    else if (DetermineFileType(path) == ContentType::CelestiaTexture)
    {
        vt = LoadVirtualTexture(path, Texture::LinearColorspace);
        if (!vt)
            return nullptr;
        tiles = std::make_unique<TerrainTiles>(std::move(vt));
        image = tiles->loadBase();
    }
    else
    {
        image = loadHeightImage(path);
    }
    if (!image)
    {
        util::GetLogger()->error("Invalid HeightMap: {}\n", path);
        return nullptr;
    }
    const int w = image->getWidth();
    // All longitudes share the same vertex at each pole.
    for (int y : {0, image->getHeight() - 1})
    {
        auto* dst = image->getPixelRow(y);
        unsigned int sum = 0;
        if (image->getComponents() == 2)
        {
            for (int x = 0; x < w; ++x)
                sum += packedHeight(dst + 2 * x);
            unsigned int value = (sum + w / 2) / w;
            for (int x = 0; x < w; ++x)
            {
                dst[2 * x] = static_cast<std::byte>(value >> 8);
                dst[2 * x + 1] = static_cast<std::byte>(value & 255);
            }
            continue;
        }
        for (int x = 0; x < w; ++x)
            sum += std::to_integer<unsigned int>(dst[x]);
        std::fill_n(dst, w, static_cast<std::byte>((sum + w / 2) / w));
    }
    TerrainBounds bounds(*image);
    return std::make_unique<TerrainData>(std::move(image), std::move(bounds), std::move(tiles), std::move(materials), levels);
}

bool
TerrainData::fitsTextureLimit(const gpu::Device* device) const
{
    const auto limit = device ? device->maxTextureSize() : gpu::SampledTexture::maxSize();
    if (image->getWidth() <= limit && image->getHeight() <= limit)
        return true;
    util::GetLogger()->error("HeightMap exceeds texture size limit {}; use a virtual texture.\n", limit);
    return false;
}

std::unique_ptr<Texture>
TerrainData::upload(ResourceSystem& system)
{
    if (!fitsTextureLimit(&system.device()))
        return nullptr;
    if (tiles && !tiles->attach(system))
        tiles.reset();
    for (auto& map : materials)
    {
        if (map)
            map->attachToResourceSystem(system);
    }
    auto terrain = std::make_unique<TerrainTexture>(system.device(), std::move(*this));
    const auto* texture = terrain->getTile(0, 0, 0).texture;
    if (!texture || !texture->isSampleable())
        return nullptr;
    return terrain;
}

TerrainTexture::TerrainTexture(gpu::Device& device, TerrainData&& data) :
    ImageTexture(device, *data.image, Texture::Wrap, Texture::NoMipMaps),
    wide(!data.bounds.wideLevels.empty()),
    uploadComponents(TextureExpansionBytes(*data.image, Texture::NoMipMaps, &device) ? 4 : data.image->getComponents()),
    levels(data.levels),
    bounds(std::move(data.bounds)),
    tiles(std::move(data.tiles)),
    materials(std::move(data.materials))
{
}
}
