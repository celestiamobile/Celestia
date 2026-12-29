// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "surfaceregions.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <utility>

#include <celutil/associativearray.h>
#include <celutil/color.h>
#include <celutil/filetype.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include "surface.h"
#include "terraintiles.h"
#include "texmanager.h"

namespace celestia::engine
{
namespace
{
const std::array<float, 256>& linearColors()
{
    static const auto table = []
    {
        std::array<float, 256> values{};
        for (unsigned i = 0; i < values.size(); ++i)
            values[i] = Color::linearizeScalar(i / 255.0f);
        return values;
    }();
    return table;
}

// GLES cannot generate mipmaps for three-channel sRGB, and would need a fourth channel in every page.
std::unique_ptr<Image> addMipmaps(std::unique_ptr<Image> image)
{
    const int size = image->getWidth();
    const int levels = std::bit_width(static_cast<unsigned>(size));
    const bool srgb = image->getFormat() == PixelFormat::sRGB || image->getFormat() == PixelFormat::sRGBA;
    if (image->getMipLevelCount() == levels || (!srgb && image->getMipLevelCount() == 1))
        return image;
    static const auto encoded = []
    {
        std::array<std::byte, 4096> values{};
        for (unsigned i = 0; i < values.size(); ++i)
            values[i] = static_cast<std::byte>(255 * Color::delinearizeScalar(i / 4095.0f) + 0.5f);
        return values;
    }();
    const auto& linear = linearColors();
    const int components = image->getComponents();
    auto result = std::make_unique<Image>(image->getFormat(), size, size, levels);
    result->setSourceAlpha(image->hasSourceAlpha());
    std::copy_n(image->getPixels(), image->getSize(), result->getPixels());
    for (int level = image->getMipLevelCount(); level < levels; ++level)
    {
        const int side = size >> level;
        for (int j = 0; j < side; ++j)
        {
            const auto* a = result->getPixelRow(level - 1, 2 * j);
            const auto* b = result->getPixelRow(level - 1, 2 * j + 1);
            auto* dst = result->getPixelRow(level, j);
            for (int x = 0; x < side; ++x)
            {
                for (int c = 0; c < components; ++c)
                {
                    const int k = 2 * x * components + c;
                    const auto p = std::to_integer<unsigned>(a[k]);
                    const auto q = std::to_integer<unsigned>(a[k + components]);
                    const auto r = std::to_integer<unsigned>(b[k]);
                    const auto s = std::to_integer<unsigned>(b[k + components]);
                    if (srgb && c < 3)
                    {
                        float sum = linear[p] + linear[q] + linear[r] + linear[s];
                        *dst++ = encoded[static_cast<unsigned>(sum * (4095.0f / 4) + 0.5f)];
                    }
                    else
                    {
                        *dst++ = static_cast<std::byte>((p + q + r + s + 2) / 4);
                    }
                }
            }
        }
    }
    return result;
}

std::unique_ptr<Image> firstChannels(Image& image, PixelFormat format, bool alphaX = false)
{
    auto packed = std::make_unique<Image>(format, image.getWidth(), image.getHeight(), image.getMipLevelCount());
    const int components = packed->getComponents();
    const int stride = image.getComponents();
    const int red = image.redOffset();
    for (int level = 0; level < image.getMipLevelCount(); ++level)
    {
        const int side = image.getWidth() >> level;
        for (int j = 0; j < side; ++j)
        {
            const auto* src = image.getPixelRow(level, j);
            auto* dst = packed->getPixelRow(level, j);
            for (int i = 0; i < side; ++i)
            {
                const auto* pixel = src + stride * i;
                auto* out = dst + components * i;
                out[0] = pixel[alphaX ? 3 : red];
                out[1] = pixel[1];
                if (components == 3)
                    out[2] = pixel[2 - red];
            }
        }
    }
    return packed;
}

}

bool
addSurfaceRegion(Surface& surface, const std::string& name, const util::AssociativeArray& data,
                 TexturePaths& paths, const std::filesystem::path& directory)
{
    bool height = data.getValue("HeightMap") != nullptr;
    auto low = data.getLength<float>("HeightMapMinElevation");
    auto high = data.getLength<float>("HeightMapMaxElevation");
    auto offset = data.getValue("ElevationOffset") ? data.getLength<float>("ElevationOffset") : std::optional{0.0f};
    if (name.empty() || data.getValue("Bounds") || data.getValue("BlendWidth") || !offset ||
        (height ? !low || !high : data.getValue("HeightMapMinElevation") ||
         data.getValue("HeightMapMaxElevation") || data.getValue("ElevationOffset")))
        return false;

    auto region = std::make_shared<SurfaceRegion>();
    auto& r = *region;
    r.name = name;
    r.low = low.value_or(0) + *offset;
    r.high = high.value_or(0) + *offset;
    if (!std::isfinite(r.high - r.low) || (height && r.low >= r.high))
        return false;

    TextureInfo info;
    auto resolve = [&](std::string_view key, std::filesystem::path& path)
    {
        if (!data.getValue(key))
            return true;
        const auto* value = data.getString(key);
        if (!value || value->empty())
            return false;
        auto file = util::U8FileName(*value);
        if (!file || file->is_absolute())
            return false;
        path = directory / "textures" / "medres" / *file;
        std::error_code ec;
        return DetermineFileType(path) == ContentType::CelestiaTexture && std::filesystem::is_regular_file(path, ec);
    };
    if (!resolve("HeightMap", r.path) || !resolve("Texture", r.materials[0]) ||
        !resolve("NormalMap", r.materials[1]) || !resolve("GroundAlbedoMap", r.materials[2]))
        return false;
    if (data.getValue("LandMaskInAlpha"))
    {
        auto mask = data.getBoolean("LandMaskInAlpha");
        if (!mask || r.materials[0].empty())
            return false;
        r.landMaskInAlpha = *mask;
    }
    bool materials = std::any_of(r.materials.begin(), r.materials.end(), [](const auto& p) { return !p.empty(); });
    if (!height && !materials)
        return false;
    if (surface.heightTexture != util::TextureHandle::Invalid)
    {
        if (!paths.getInfo(surface.heightTexture, TextureResolution::medres, info))
            return false;
        r.previous = info.regions;
        if (!r.previous)
        {
            if (DetermineFileType(info.path) != ContentType::CelestiaTexture)
                return false;
            auto base = std::make_shared<SurfaceRegion>();
            base->path = info.path;
            base->low = surface.heightMinElevation;
            base->high = surface.heightMaxElevation;
            for (auto resolution : {TextureResolution::lores, TextureResolution::hires})
                if (paths.getInfo(surface.heightTexture, resolution, info) &&
                    DetermineFileType(info.path) != ContentType::CelestiaTexture)
                    return false;
            r.previous = std::move(base);
        }
        for (auto* p = r.previous.get(); p; p = p->previous.get())
            if (p->name == name)
                return false;
    }
    // Reject incompatible heights before they affect culling or the shared range.
    r.heightTileSize = r.previous ? r.previous->heightTileSize : 0;
    if (height)
    {
        auto descriptor = LoadVirtualTextureInfo(r.path);
        bool valid = descriptor && descriptor->tileSize <= 1024 &&
                     descriptor->baseSplit <= TerrainLOD::MaxLevel &&
                     (!r.heightTileSize || descriptor->tileSize == r.heightTileSize) && descriptor->hasRoot();
        if (valid && !r.heightTileSize && r.previous)
        {
            for (auto tier : {TextureResolution::lores, TextureResolution::medres, TextureResolution::hires})
            {
                if (!paths.getInfo(surface.heightTexture, tier, info) || info.path.empty())
                    continue;
                auto body = LoadVirtualTextureInfo(info.path);
                if (!body || body->tileSize != descriptor->tileSize || (body->tileSize << (body->baseSplit + 1)) > 4096)
                {
                    valid = false;
                    break;
                }
            }
        }
        if (valid)
        {
            r.heightTileSize = descriptor->tileSize;
        }
        else
        {
            util::GetLogger()->error("Ignoring invalid or incompatible regional height map {}\n", r.path);
            if (!materials)
                return false;
            r.path.clear();
            height = false;
        }
    }
    // Without elevations of its own, a region must not change how the body's are stored.
    r.minimum = height ? std::min({0.0f, surface.heightMinElevation, r.low}) : surface.heightMinElevation;
    r.maximum = height ? std::max({0.0f, surface.heightMaxElevation, r.high}) : surface.heightMaxElevation;
    if (!std::isfinite(r.maximum - r.minimum))
        return false;
    surface.heightTexture = paths.registerRegions(region, surface.heightTexture);
    surface.regionalMaterials |= !r.materials[0].empty() || !r.materials[1].empty();
    surface.heightMinElevation = r.minimum;
    surface.heightMaxElevation = r.maximum;
    return true;
}

SurfaceRegions::SurfaceRegions(std::shared_ptr<const SurfaceRegion> regions, RegionMap map,
                               const std::filesystem::path& body) :
    catalog(std::move(regions)), channel(map)
{
    if (DetermineFileType(body) == ContentType::CelestiaTexture)
        bodyHeights = body;
}

std::unique_ptr<VirtualTexture>
SurfaceRegions::material(RegionMap map) const
{
    auto layers = std::make_shared<SurfaceRegions>(catalog, map);
    auto texture = layers->index();
    if (texture)
        texture->regionalMaterial = std::move(layers);
    return texture;
}

std::unique_ptr<VirtualTexture>
SurfaceRegions::index()
{
    sources.clear();
    materialNodes.clear();
    candidates.clear();
    coverage.clear();
    splits.nodes.reset();
    const bool height = channel == RegionMap::Height;
    size = 0;
    int split = 0;
    std::vector<const SurfaceRegion*> order;
    for (auto* r = catalog.get(); r; r = r->previous.get())
        order.push_back(r);
    std::reverse(order.begin(), order.end());
    for (const auto* r : order)
    {
        const auto& path = !height ? r->materials[static_cast<unsigned>(channel)]
                         : r->name.empty() && !bodyHeights.empty() ? bodyHeights : r->path;
        const bool survey = height && !r->name.empty();
        auto layout = !height ? TileLayout::Material : survey ? TileLayout::Survey : TileLayout::Ordinary;
        auto vt = path.empty() ? nullptr : LoadVirtualTexture(path, Texture::LinearColorspace, layout);
        int side = vt ? vt->getWidth() / vt->getUTileCount(0) : 0;
        auto populated = [](const auto& root)
        {
            return root.tile || std::any_of(root.children.begin(), root.children.end(), [](const auto& p) { return p != nullptr; });
        };
        if (vt && ((height && !survey) || std::any_of(vt->tileTree.begin(), vt->tileTree.end(), populated)) &&
            vt->getLODCount() >= 1 && (survey || vt->getWidth() <= (height ? 4096 : 65536)) &&
            side <= (height ? 1024 : 2048) && (height || vt->getUTileCount(0) <= 32) && (!size || size == side))
        {
            size = side;
            int base = static_cast<int>(vt->baseSplit);
            // Only the body's own height map determines the resident grid.
            if (!height)
                split = sources.empty() ? base : std::min(split, base);
            else if (!survey)
                split = base;
            sources.push_back({r, std::move(vt), {}});
            continue;
        }
        if (!path.empty())
            util::GetLogger()->error("Ignoring invalid or incompatible regional map {}\n", path);
    }
    if (sources.empty() && height)
    {
        size = 64;
        return std::unique_ptr<VirtualTexture>(new VirtualTexture(0, size));
    }
    if (sources.empty())
        return nullptr;
    std::unique_ptr<VirtualTexture> result(new VirtualTexture(split, size));
    baseDepth = split;
    if (channel == RegionMap::Surface)
        result->colorspace = Texture::sRGBColorspace;
    if (!height)
        materialNodes.resize(2);
    for (auto& source : sources)
    {
        auto& vt = *source.texture;
        vt.landMaskInAlpha = channel == RegionMap::Surface && source.region->landMaskInAlpha;
        if (!height)
            vt.channel = channel;
        auto visit = [&](auto& self, const VirtualTexture::TileQuadtreeNode& node, int d, int x, int y, bool parent) -> void
        {
            if (node.tile && (!height || d > split))
            {
                result->nResolutionLevels = std::max(result->nResolutionLevels, static_cast<unsigned>(d + 1));
                if (height)
                {
                    if (coverage.size() <= static_cast<unsigned>(d))
                        coverage.resize(d + 1);
                    coverage[d].add(x, y, 2 << d, parent);
                    if (sources.size() > 1)
                    {
                        if (source.footprint.size() <= static_cast<unsigned>(d))
                            source.footprint.resize(d + 1);
                        source.footprint[d].add(x, y, 2 << d, parent);
                    }
                }
                else
                {
                    unsigned index = x >> d;
                    for (int shift = d - 1; shift >= 0; --shift)
                    {
                        auto& ancestor = materialNodes[index];
                        ancestor.firstDetail = std::min(ancestor.firstDetail, d);
                        auto& child = ancestor.children[((x >> shift) & 1) + 2 * ((y >> shift) & 1)];
                        if (!child)
                            child = materialNodes.size();
                        index = child;
                        if (index == materialNodes.size())
                            materialNodes.emplace_back();
                    }
                    auto& head = materialNodes[index].head;
                    candidates.push_back({&vt, node.tile.get(), head});
                    head = candidates.size();
                    if (d == static_cast<int>(vt.baseSplit))
                    {
                        for (int a = 0; a < d; ++a)
                            splits.nodes.set(RegionalSplits::index(a, x >> (d - a), y >> (d - a)));
                    }
                }
            }
            for (int i = 0; i < 4; ++i)
                if (node.children[i])
                    self(self, *node.children[i], d + 1, 2 * x + i % 2, 2 * y + i / 2, node.tile != nullptr);
        };
        for (int i = 0; i < 2; ++i)
            visit(visit, vt.tileTree[i], 0, i, 0, false);
    }
    return result;
}

void
SurfaceRegions::attach(ResourceSystem& system) const
{
    for (const auto& source : sources)
        source.texture->attachToResourceSystem(system);
}

SurfaceRegions::MaterialSelection
SurfaceRegions::selectMaterial(int depth, int x, int y, int requested) const
{
    MaterialSelection result;
    unsigned index = x >> depth;
    for (int d = 0; ; ++d)
    {
        const auto& node = materialNodes[index];
        bool selected = false;
        for (unsigned i = node.head; i;)
        {
            const auto& candidate = candidates[i - 1];
            int lod = d - static_cast<int>(candidate.texture->baseSplit);
            if ((d <= requested || lod == 0) && candidate.tile->state != VirtualTexture::TileState::Failed)
            {
                if (!selected)
                {
                    result.texture = candidate.texture;
                    result.lod = lod;
                    result.meshLevel = d;
                    selected = true;
                }
                if (candidate.tile->state == VirtualTexture::TileState::Loaded)
                {
                    result.resident = candidate.texture;
                    result.residentLod = lod;
                    break;
                }
            }
            i = candidate.next;
        }
        if (d == depth)
        {
            // A descendant can require refinement without covering this whole patch.
            if (node.firstDetail <= requested)
                result.meshLevel = requested;
            return result;
        }
        int shift = depth - d - 1;
        index = node.children[((x >> shift) & 1) + 2 * ((y >> shift) & 1)];
        if (!index)
            return result;
    }
}

int
TerrainView::regionalLevel(int depth, int x, int y) const
{
    int level = -1;
    for (std::size_t i = 0; i < materials.size(); ++i)
        if (materials[i])
            level = std::max(level, materials[i]->selectMaterial(depth, x, y, regionalLevels[i]).meshLevel);
    return level;
}

bool
SurfaceRegions::hasPage(int depth, int x, int y, bool inherit) const
{
    do
    {
        for (const auto& source : sources)
            if (source.texture->findTile(depth, x, y))
                return true;
        x >>= 1;
        y >>= 1;
    } while (inherit && --depth > baseDepth);
    return false;
}

TerrainWindow
SurfaceRegions::fixedParent(const TerrainWindow& view) const
{
    // One fallback atlas: use the nearest authored level under the detail window.
    // Prefer a compact footprint, otherwise keep the local four-by-four area.
    for (int d = view.level - 1; d > baseDepth; --d)
    {
        if (d >= static_cast<int>(coverage.size()) || coverage[d].bottom < 0)
            continue;
        int rows = 1 << d;
        int shift = view.level - d;
        int x = ((view.x >> shift) + 2 * rows - 1) % (2 * rows);
        int y = std::clamp((view.y >> shift) - 1, 0, std::max(0, rows - 4));
        TerrainWindow local{d, x, y, view.maxLevel - shift};
        local.anchored = true;
        // Any four-page window containing the fine origin lies within
        // three cells of it. Include inherited pages in the same footprint.
        TileCoverage footprint;
        bool needed = false;
        bool localNeeded = false;
        for (int page = 0; page < 49; ++page)
        {
            int u = ((view.x >> shift) + page % 7 - 3 + 2 * rows) % (2 * rows);
            int v = (view.y >> shift) + page / 7 - 3;
            if (v < 0 || v >= rows)
                continue;
            bool authored = hasPage(d, u, v);
            if (!authored && (d <= baseDepth + 1 || !hasPage(d - 1, u / 2, v / 2, true)))
                continue;
            footprint.add(u, v, 2 * rows, true);
            if (!authored)
                continue;
            if (view.anchored && shift <= 2)
            {
                // A fully replaced parent adds no coverage. Test only the
                // displayed window, not the bounds of unrelated surveys.
                int scale = 1 << shift;
                bool covered = true;
                for (int i = 0; covered && i < scale * scale; ++i)
                {
                    int col = u * scale + i % scale;
                    int row = v * scale + i / scale;
                    covered = view.pageIndex(view.level, col, row) >= 0 && hasPage(view.level, col, row);
                }
                if (covered)
                    continue;
            }
            needed = true;
            localNeeded |= local.pageIndex(d, u, v) >= 0;
        }
        if (needed && footprint.fits())
        {
            local.x = (footprint.left + 2 * rows) % (2 * rows);
            local.y = footprint.top;
            return local;
        }
        if (localNeeded)
            return local;
    }
    return {};
}

float
SurfaceRegions::levels() const
{
    const float range = catalog->maximum - catalog->minimum;
    // Adjacent draws must evaluate identical gradient spacing and shadow bias.
    float step = 0;
    for (const auto& source : sources)
        step = std::max(step, source.region->high - source.region->low);
    return step > 0 && range > step ? std::min(65535.0f, 255.0f * (range / step)) : 255.0f;
}

bool
SurfaceRegions::wide() const
{
    // Enlarging one map beneath another needs values between its steps.
    if (sources.size() > 1 || levels() > 255.0f)
        return true;
    if (sources.empty())
        return catalog->minimum != catalog->maximum;
    // Uncovered ground must stay on the ellipsoid, not at the nearest step.
    const float datum = -255.0f * catalog->minimum / (catalog->maximum - catalog->minimum);
    return !sources.front().region->name.empty() && std::abs(datum - std::round(datum)) > 1.0e-3f;
}

std::optional<SurveyPages>
SurfaceRegions::separatePages() const
{
    if (channel != RegionMap::Height || sources.size() != 1)
        return std::nullopt;
    const auto& r = *sources.front().region;
    const float range = catalog->maximum - catalog->minimum;
    SurveyPages pages;
    pages.offset = (r.low - catalog->minimum) / range;
    pages.scale = (r.high - r.low) / range;
    return pages;
}

std::unique_ptr<Image>
SurfaceRegions::separatePage(int depth, int x, int y) const
{
    return composePage(depth, x, y, true, nullptr, nullptr);
}

std::unique_ptr<Image>
SurfaceRegions::loadMaterial(const std::filesystem::path& path, RegionMap map, int side, bool srgb,
                             std::function<bool(std::size_t)> reserve, bool landMaskInAlpha)
{
    const auto type = DetermineFileType(path);
    auto tile = type == ContentType::DDS || type == ContentType::DXT5NormalMap
        ? LoadDDSImage(path, { .requireUncompressed = true, .maxTextureSize = side,
                               .oversize = DDSOversize::Regional, .completeMipChain = map == RegionMap::Surface && srgb,
                               .reserve = std::move(reserve) })
        : Image::load(path);
    if (!tile)
        return nullptr;
    if (tile->getWidth() > side || tile->getHeight() != tile->getWidth() || tile->isCompressed() ||
        !std::has_single_bit(static_cast<unsigned>(tile->getWidth())) || tile->getComponents() < 3)
    {
        util::GetLogger()->error("Invalid regional tile {}\n", path);
        return nullptr;
    }
    if (map == RegionMap::Normal)
        tile = firstChannels(*tile, PixelFormat::RG8, type == ContentType::DXT5NormalMap && tile->getComponents() == 4);
    if (map == RegionMap::Surface && ((!landMaskInAlpha && tile->hasAlpha()) || tile->getFormat() == PixelFormat::BGR))
        tile = firstChannels(*tile, PixelFormat::RGB);
    if (map == RegionMap::Surface && srgb)
        tile->forceSRGB();
    else
        tile->forceLinear();
    return addMipmaps(std::move(tile));
}

std::unique_ptr<Image>
SurfaceRegions::compose(int depth, int x, int y, bool* regional) const
{
    return composePage(depth, x, y, false, nullptr, regional);
}

std::unique_ptr<Image>
SurfaceRegions::composePage(int depth, int x, int y, bool rawParent, DecodeCache* cache, bool* regional) const
{
    const bool wide = !rawParent && this->wide();
    if (regional)
        *regional = false;
    // A complete tile replaces all lower layers. Keep the decoder's
    // buffer when its samples already use the shared elevation range.
    for (auto it = sources.rbegin(); it != sources.rend(); ++it)
    {
        const auto& vt = *it->texture;
        auto* entry = vt.findTile(depth, x, y);
        if (!entry)
            continue;
        auto path = vt.tileFile(depth - vt.baseSplit, x, y);
        auto tile = loadHeightImage(path, size);
        if (!tile)
        {
            util::GetLogger()->error("Invalid regional height tile {}\n", path);
            continue;
        }
        if (regional)
            *regional = !it->region->name.empty();
        const auto& r = *it->region;
        if (!wide)
            return tile;
        std::array<unsigned, 256> values;
        for (unsigned i = 0; i < values.size(); ++i)
        {
            float h = std::lerp(r.low, r.high, i / 255.0f);
            values[i] = static_cast<unsigned>((h - catalog->minimum) / (catalog->maximum - catalog->minimum) * 65535 + 0.5f);
        }
        auto result = std::make_unique<Image>(PixelFormat::LumAlpha, size, size);
        for (int j = 0; j < size; ++j)
        {
            auto* src = tile->getPixelRow(j);
            auto* dst = result->getPixelRow(j);
            for (int i = 0; i < size; ++i)
            {
                unsigned value = values[std::to_integer<unsigned>(src[i])];
                dst[2 * i] = static_cast<std::byte>(value >> 8);
                dst[2 * i + 1] = static_cast<std::byte>(value & 255);
            }
        }
        return result;
    }
    auto load = [&](const VirtualTexture& vt, int level, int column, int row) -> std::shared_ptr<Image>
    {
        auto path = vt.tileFile(level - vt.baseSplit, column, row);
        if (cache)
        {
            std::scoped_lock lock(cache->mutex);
            for (const auto& [key, image] : cache->entries)
                if (key == path && image)
                    return image;
        }
        auto tile = loadHeightImage(path, size);
        if (!tile)
        {
            util::GetLogger()->error("Invalid regional height tile {}\n", path);
            return nullptr;
        }
        if (!cache)
            return tile;
        std::scoped_lock lock(cache->mutex);
        auto& entry = cache->entries[cache->next++ % cache->entries.size()];
        entry = {std::move(path), std::move(tile)};
        return entry.second;
    };
    auto image = std::make_unique<Image>(wide ? PixelFormat::LumAlpha : PixelFormat::Luminance, size, size);
    const float range = catalog->maximum - catalog->minimum;
    auto store = [&](std::byte* row, int i, float elevation)
    {
        float normalized = range > 0 ? (elevation - catalog->minimum) / range : 0.0f;
        unsigned value = static_cast<unsigned>(normalized * (wide ? 65535.0f : 255.0f) + 0.5f);
        if (wide)
            row[2 * i] = static_cast<std::byte>(value >> 8);
        row[wide ? 2 * i + 1 : i] = static_cast<std::byte>(value & 255);
    };
    auto winner = [&](int level, int u, int v) -> std::pair<std::shared_ptr<Image>, const SurfaceRegion*>
    {
        for (auto it = sources.rbegin(); it != sources.rend(); ++it)
            if (it->texture->findTile(level, u, v))
                if (auto tile = load(*it->texture, level, u, v))
                    return {std::move(tile), it->region};
        return {};
    };
    for (int level = depth - 1; level >= 0; --level)
    {
        const int shift = depth - level;
        auto [tile, source] = winner(level, x >> shift, y >> shift);
        if (!tile)
            continue;
        if (regional)
            *regional = !source->name.empty();
        const int mask = (1 << shift) - 1;
        const double scale = 1.0 / (1 << shift);
        // Interpolate enlarged tiles as the GPU would, continuing into their neighbors.
        auto position = [&](int page, int i)
        {
            double p = ((page & mask) * static_cast<double>(size) + i + 0.5) * scale - 0.5;
            int first = static_cast<int>(std::floor(p));
            return std::pair{first, static_cast<float>(p - first)};
        };
        auto sample = [rawParent](const SurfaceRegion& r, std::byte pixel)
        {
            float value = std::to_integer<unsigned>(pixel) / 255.0f;
            return rawParent ? value : std::lerp(r.low, r.high, value);
        };
        // Keep just the one-texel border, converted to the shared datum before filtering.
        std::array<std::vector<float>, 9> borders;
        for (int n = 0; n < 9; ++n)
        {
            const int dx = n % 3 - 1;
            const int dy = n / 3 - 1;
            const int column = ((x >> shift) + dx) & ((2 << level) - 1);
            const int row = (y >> shift) + dy;
            auto touches = [&](int page, int d)
            {
                return d == 0 || (d < 0 ? position(page, 0).first < 0 : position(page, size - 1).first + 1 >= size);
            };
            if (n == 4 || !touches(x, dx) || !touches(y, dy) || row < 0 || row >= 1 << level)
                continue;
            auto [neighbor, region] = winner(level, column, row);
            if (!neighbor)
                continue;
            auto& border = borders[n];
            border.resize(dx && dy ? 1 : size);
            for (int i = 0; i < static_cast<int>(border.size()); ++i)
            {
                int u = dx ? (dx < 0 ? size - 1 : 0) : i;
                int v = dy ? (dy < 0 ? size - 1 : 0) : i;
                border[i] = sample(*region, neighbor->getPixelRow(v)[u]);
            }
        }
        auto texel = [&](int column, int row)
        {
            int dx = column < 0 ? -1 : column >= size ? 1 : 0;
            int dy = row < 0 ? -1 : row >= size ? 1 : 0;
            const auto& border = borders[4 + 3 * dy + dx];
            if (!border.empty())
                return border[dx ? (dy ? 0 : row) : column];
            return sample(*source, tile->getPixelRow(std::clamp(row, 0, size - 1))[std::clamp(column, 0, size - 1)]);
        };
        for (int j = 0; j < size; ++j)
        {
            auto* row = image->getPixelRow(j);
            const auto [v, fy] = position(y, j);
            for (int i = 0; i < size; ++i)
            {
                const auto [u, fx] = position(x, i);
                float value = std::lerp(std::lerp(texel(u, v), texel(u + 1, v), fx),
                                        std::lerp(texel(u, v + 1), texel(u + 1, v + 1), fx), fy);
                if (rawParent)
                    row[i] = static_cast<std::byte>(value * 255 + 0.5f);
                else
                    store(row, i, value);
            }
        }
        return image;
    }
    if (rawParent)
        return nullptr;
    // No elevation source: repeat one row at the ellipsoid datum.
    auto* row = image->getPixelRow(0);
    for (int i = 0; i < size; ++i)
        store(row, i, 0.0f);
    for (int j = 1; j < size; ++j)
        std::copy_n(row, size * image->getComponents(), image->getPixelRow(j));
    return image;
}
}
