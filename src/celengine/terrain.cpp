// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrain.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>
#include <utility>

#include <celutil/associativearray.h>
#include <celutil/filetype.h>
#include <celutil/logger.h>
#include "body.h"
#include "glsupport.h"
#include "surface.h"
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
    auto shadows = data.getBoolean("HeightMapShadows");
    if (!map && !shadows && !groundMap && !data.getValue("HeightMapMinElevation") && !data.getValue("HeightMapMaxElevation"))
        return;
    if (map && map->empty())
    {
        surface.heightTexture = util::TextureHandle::Invalid;
        surface.heightMinElevation = surface.heightMaxElevation = 0.0f;
        surface.heightMapShadows = false;
        surface.groundAlbedoTexture = util::TextureHandle::Invalid;
        return;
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
    surface.heightMinElevation = *low;
    surface.heightMaxElevation = *high;
    surface.heightMapShadows = shadows.value_or(surface.heightMapShadows);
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

TerrainBounds::TerrainBounds(const Image& image)
{
    const int w = image.getWidth();
    const int h = image.getHeight();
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
                    auto v = std::to_integer<std::uint8_t>(row[i < 0 ? w - 1 : i == w ? 0 : i]);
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

TerrainBounds::Range
TerrainBounds::at(int level, int x, int y) const
{
    int depth = std::min(level, static_cast<int>(levels.size()) - 1);
    int shift = level - depth;
    return levels[depth][(y >> shift) * (2 << depth) + (x >> shift)];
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
        if (level + 1 == static_cast<int>(levels.size()) || level == ClearanceLevel)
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
loadHeightImage(const std::filesystem::path& path)
{
    auto image = Image::load(path);
    if (!image || !image->isValid() || image->isCompressed())
        return nullptr;
    image->forceLinear();
    int stride = image->getComponents();
    if (stride == 1)
        return image;
    auto channel = std::make_unique<Image>(PixelFormat::Luminance, image->getWidth(), image->getHeight());
    for (int y = 0; y < image->getHeight(); ++y)
    {
        const auto* row = image->getPixelRow(y);
        auto* dst = channel->getPixelRow(y);
        for (int x = 0; x < image->getWidth(); ++x)
            dst[x] = row[x * stride];
    }
    return channel;
}

std::unique_ptr<TerrainData>
TerrainData::load(const std::filesystem::path& path)
{
    std::unique_ptr<TerrainTiles> tiles;
    std::unique_ptr<Image> image;
    if (DetermineFileType(path) == ContentType::CelestiaTexture)
    {
        auto vt = LoadVirtualTexture(path, Texture::LinearColorspace);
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
        for (int x = 0; x < w; ++x)
            sum += std::to_integer<unsigned int>(dst[x]);
        std::fill_n(dst, w, static_cast<std::byte>((sum + w / 2) / w));
    }
    TerrainBounds bounds(*image);
    return std::make_unique<TerrainData>(std::move(image), std::move(bounds), std::move(tiles));
}

std::unique_ptr<Texture>
TerrainData::upload(ResourceSystem* system)
{
    if (image->getWidth() > gl::maxTextureSize || image->getHeight() > gl::maxTextureSize)
    {
        util::GetLogger()->error("HeightMap exceeds GL texture size limit {}; use a virtual texture.\n", gl::maxTextureSize);
        return nullptr;
    }
    if (tiles && (!system || !tiles->attach(*system)))
        tiles.reset();
    return std::make_unique<TerrainTexture>(std::move(*this));
}

TerrainTexture::TerrainTexture(TerrainData&& data) :
    ImageTexture(*data.image, Texture::Wrap, Texture::NoMipMaps),
    bounds(std::move(data.bounds)),
    tiles(std::move(data.tiles))
{
}
}
