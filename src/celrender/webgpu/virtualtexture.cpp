// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "virtualtexture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <utility>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celimage/image.h>
#include <celutil/filetype.h>

#include "buffer.h"
#include "context.h"
#include "engineuploads.h"

namespace celestia::render::webgpu
{

using engine::VirtualTileAddress;

namespace
{

std::uint64_t tileBytes(unsigned int size)
{
    return (std::uint64_t(size) * size * 4 - 1) / 3 * 4;
}

} // namespace

struct VirtualTexture::Impl
{
    enum class State { Idle, Loading, Resident, Failed };
    struct Entry
    {
        VirtualTileAddress address;
        std::filesystem::path path;
        State state{ State::Idle };
        std::uint64_t lastUsed{ 0 };
        std::uint32_t slot{ 0 };
    };
    struct Ready
    {
        std::uint32_t node;
        std::unique_ptr<engine::Image> image;
        std::string error;
    };
    struct Queue
    {
        std::mutex mutex;
        std::deque<Ready> ready;
    };

    Impl(Context& value, engine::ResourceSystem& resources) : context(value), system(resources) {}

    void request(std::uint32_t index)
    {
        auto& entry = entries[index];
        entry.lastUsed = system.currentFrame();
        if (entry.path.empty() || entry.state != State::Idle || inFlight >= slots.size())
            return;
        entry.state = State::Loading;
        ++inFlight;
        system.submit([shared = queue, index, path = entry.path]
        {
            Ready result{ index, engine::Image::load(path, true), {} };
            if (result.image == nullptr)
                result.error = "Could not decode virtual texture tile: " + path.string();
            else if (!std::has_single_bit(static_cast<unsigned int>(result.image->getWidth())) ||
                     !std::has_single_bit(static_cast<unsigned int>(result.image->getHeight())))
                result.error = "Virtual texture tiles must have power-of-two dimensions: " + path.string();
            else if (result.image->isCompressed())
                result.image = decompressImage(*result.image, result.error);
            std::scoped_lock lock(shared->mutex);
            shared->ready.push_back(std::move(result));
        });
    }

    bool submitRequests(std::string& error)
    {
        std::stable_sort(requested.begin(), requested.end(), [&](auto lhs, auto rhs)
        {
            return entries[lhs].address.level < entries[rhs].address.level;
        });
        std::size_t accepted = 0;
        auto end = requested.begin();
        while (end != requested.end())
        {
            auto next = std::find_if(end, requested.end(), [&](auto index)
            {
                return entries[index].address.level != entries[*end].address.level;
            });
            auto count = static_cast<std::size_t>(next - end);
            if (accepted == 0 && count > slots.size())
            {
                requested.clear();
                error = "Visible base tiles exceed the WebGPU virtual texture residency budget.";
                return false;
            }
            if (accepted != 0 && accepted + count > slots.size())
                break;
            accepted += count;
            end = next;
        }
        for (auto current = requested.begin(); current != end; ++current)
            request(*current);
        requested.clear();
        return true;
    }

    bool growAtlas(unsigned int size)
    {
        if (size <= slotSize)
            return true;
        if (size > context.limits().maxTextureDimension2D)
        {
            failure = "Virtual texture tile dimensions exceed the device's texture limit.";
            return false;
        }
        unsigned int newGrid = grid;
        unsigned int newLayers = layers;
        while (size > context.limits().maxTextureDimension2D / newGrid)
        {
            if (newLayers > context.limits().maxTextureArrayLayers / 4)
            {
                failure = "Mixed-size virtual texture tiles exceed the device's array layer limit.";
                return false;
            }
            newGrid /= 2;
            newLayers *= 4;
        }
        if (newLayers > context.limits().maxTextureArrayLayers ||
            (slots.size() > 1 && tileBytes(size) > byteBudget / slots.size()))
        {
            failure = "Mixed-size virtual texture tiles exceed the residency budget or array layer limit.";
            return false;
        }
        auto atlas = Texture2D::createTileAtlas(context, size, newGrid, newLayers, options, failure);
        if (atlas == nullptr)
            return false;
        atlas->m_normalInAlphaGreen = texture->m_normalInAlphaGreen;
        atlas->m_hasAlpha = texture->m_hasAlpha;
        atlas->m_virtualMapping = texture->m_virtualMapping;
        auto encoder = context.device().CreateCommandEncoder();
        for (auto node : slots)
        {
            if (node == 0)
                continue;
            auto slot = entries[node].slot;
            auto& mapping = nodes[node];
            for (unsigned int level = 0; level <= static_cast<unsigned int>(mapping.atlas[3]); ++level)
            {
                auto oldStride = slotSize >> level;
                auto newStride = size >> level;
                wgpu::TexelCopyTextureInfo source;
                source.texture = texture->texture();
                source.mipLevel = level;
                source.origin = { (slot % grid) * oldStride, ((slot / grid) % grid) * oldStride,
                                  slot / (grid * grid) };
                wgpu::TexelCopyTextureInfo destination;
                destination.texture = atlas->texture();
                destination.mipLevel = level;
                destination.origin = { (slot % newGrid) * newStride, ((slot / newGrid) % newGrid) * newStride,
                                       slot / (newGrid * newGrid) };
                wgpu::Extent3D extent{ std::max(1u, mapping.storage[1] >> level),
                                       std::max(1u, mapping.storage[2] >> level), 1 };
                encoder.CopyTextureToTexture(&source, &destination, &extent);
            }
            float scale = 1.0f / newGrid;
            mapping.atlas = { (slot % newGrid) * scale, ((slot / newGrid) % newGrid) * scale,
                              scale, mapping.atlas[3] };
            mapping.storage[0] = slot / (newGrid * newGrid);
        }
        auto commands = encoder.Finish();
        context.queue().Submit(1, &commands);
        if (!context.healthy())
        {
            failure = "Could not preserve resident virtual texture tiles while growing the atlas.";
            return false;
        }
        *texture = std::move(*atlas);
        grid = newGrid;
        layers = newLayers;
        slotSize = size;
        return true;
    }

    bool hasResidentDescendant(std::uint32_t index) const
    {
        auto ancestor = entries[index].address;
        for (auto resident : slots)
        {
            if (resident == 0 || resident == index)
                continue;
            auto address = entries[resident].address;
            if (address.level > ancestor.level &&
                (address.u >> (address.level - ancestor.level)) == ancestor.u &&
                (address.v >> (address.level - ancestor.level)) == ancestor.v)
                return true;
        }
        return false;
    }

    void evict(std::uint32_t node)
    {
        slots[entries[node].slot] = 0;
        entries[node].state = State::Idle;
        nodes[node].atlas = {};
    }

    std::optional<std::uint32_t> slot()
    {
        auto free = std::ranges::find(slots, 0u);
        if (free != slots.end())
            return static_cast<std::uint32_t>(free - slots.begin());
        std::uint32_t oldest = 0;
        for (auto node : slots)
        {
            const auto& entry = entries[node];
            if (entry.lastUsed == system.currentFrame() || hasResidentDescendant(node))
                continue;
            if (oldest == 0 || entry.lastUsed < entries[oldest].lastUsed)
                oldest = node;
        }
        if (oldest == 0)
            return std::nullopt;
        auto result = entries[oldest].slot;
        evict(oldest);
        return result;
    }

    void visit(std::uint32_t index, const Eigen::Matrix4f& clip, const Eigen::Vector3f& eye,
               const std::array<float, 4>& transform, unsigned int width, unsigned int height)
    {
        const auto rectangle = nodes[index].rectangle;
        float u = (rectangle[0] + rectangle[2] * 0.5f - transform[2]) / transform[0];
        float v = (rectangle[1] + rectangle[3] * 0.5f - transform[3]) / transform[1];
        float theta = (1 - u) * 2 * std::numbers::pi_v<float>;
        float phi = (0.5f - v) * std::numbers::pi_v<float>;
        Eigen::Vector3f center(std::cos(phi) * std::cos(theta), std::sin(phi),
                               std::cos(phi) * std::sin(theta));
        float angle = std::min(std::numbers::pi_v<float>,
            std::numbers::pi_v<float> * (rectangle[2] / std::abs(transform[0]) +
                                         rectangle[3] * 0.5f / std::abs(transform[1])));
        float radius = 2 * std::sin(angle * 0.5f);
        for (int axis = 0; axis < 3; ++axis)
            for (float sign : { -1.0f, 1.0f })
            {
                Eigen::RowVector4f plane = clip.row(3) + sign * clip.row(axis);
                if (plane.head<3>().dot(center) + plane.w() + plane.head<3>().norm() * radius < 0)
                    return;
            }
        if (eye.norm() > 1 && eye.dot(center) + radius * eye.norm() < 1)
            return;

        if (!entries[index].path.empty())
            requested.push_back(index);
        float w = clip.row(3).head<3>().dot(center) + clip(3, 3);
        float nearW = w - clip.row(3).head<3>().norm() * radius;
        float diameter = std::max(width * clip.row(0).head<3>().norm(),
                                  height * clip.row(1).head<3>().norm()) * radius;
        if (entries[index].address.level >= descriptor.baseSplit &&
            nearW > 0 && diameter <= descriptor.tileSize * nearW)
            return;
        // Walk only existing branches; never enumerate an entire high-resolution level.
        for (auto child : nodes[index].children)
            if (child != 0)
                visit(child, clip, eye, transform, width, height);
    }

    void visitRegion(std::uint32_t index, const std::array<float, 4>& bounds, float density)
    {
        const auto rectangle = nodes[index].rectangle;
        if (rectangle[0] > bounds[2] || rectangle[1] > bounds[3] ||
            rectangle[0] + rectangle[2] < bounds[0] || rectangle[1] + rectangle[3] < bounds[1])
            return;
        if (!entries[index].path.empty())
            requested.push_back(index);
        if (entries[index].address.level >= descriptor.baseSplit && density * rectangle[3] <= descriptor.tileSize)
            return;
        for (auto child : nodes[index].children)
            if (child != 0)
                visitRegion(child, bounds, density);
    }

    Context& context;
    engine::ResourceSystem& system;
    engine::VirtualTextureDescriptor descriptor;
    Texture2D::Options options;
    std::unique_ptr<Texture2D> texture;
    std::vector<VirtualTextureNode> nodes;
    std::vector<Entry> entries;
    std::vector<std::uint32_t> slots;
    std::vector<std::uint32_t> requested;
    std::shared_ptr<Queue> queue{ std::make_shared<Queue>() };
    std::string failure;
    unsigned int grid{ 1 };
    unsigned int layers{ 1 };
    unsigned int slotSize{ 0 };
    std::size_t byteBudget{ 0 };
    unsigned int inFlight{ 0 };
};

VirtualTexture::VirtualTexture(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{
    m_impl->system.registerCache(this);
}

VirtualTexture::~VirtualTexture()
{
    m_impl->system.unregisterCache(this);
}

std::unique_ptr<VirtualTexture>
VirtualTexture::create(Context& context, engine::ResourceSystem& system,
                       const engine::VirtualTextureDescriptor& descriptor,
                       const Texture2D::Options& options, std::string& error, std::size_t byteBudget)
{
    engine::VirtualTextureLayout layout;
    if (!layout.scan(descriptor, error))
        return nullptr;
    auto impl = std::make_unique<Impl>(context, system);
    impl->descriptor = descriptor;
    impl->options = options;
    impl->slotSize = descriptor.tileSize;
    impl->byteBudget = byteBudget;
    if (byteBudget == 0)
    {
        error = "Virtual texture residency budget must be positive.";
        return nullptr;
    }
    auto bytesPerTile = tileBytes(descriptor.tileSize);
    // Pack small tiles in 2D; array layers also accommodate device-sized tiles.
    while (std::size_t(impl->grid) * impl->grid * impl->layers < layout.tiles().size())
    {
        auto count = std::uint64_t(impl->grid) * impl->grid * impl->layers;
        if (count > byteBudget / bytesPerTile / 2)
            break;
        bool growGrid = descriptor.tileSize <= context.limits().maxTextureDimension2D / (impl->grid * 2) &&
                        count <= byteBudget / bytesPerTile / 4;
        if (growGrid && ((impl->layers == 1 && layout.tiles().size() > count * 2) ||
                        impl->layers > context.limits().maxTextureArrayLayers / 2))
            impl->grid *= 2;
        else if (impl->layers <= context.limits().maxTextureArrayLayers / 2)
            impl->layers *= 2;
        else
            break;
    }
    impl->texture = Texture2D::createTileAtlas(context, descriptor.tileSize, impl->grid, impl->layers, options, error);
    if (impl->texture == nullptr)
        return nullptr;
    impl->texture->m_normalInAlphaGreen =
        DetermineFileType(std::filesystem::path("." + descriptor.type), true) == ContentType::DXT5NormalMap;
    impl->slots.resize(impl->grid * impl->grid * impl->layers);
    impl->nodes.resize(3);
    impl->nodes[0].atlas[2] = 1;
    impl->nodes[0].rectangle[0] = options.addressU == wgpu::AddressMode::ClampToEdge ? 1.0f : 0.0f;
    impl->nodes[0].rectangle[1] = options.addressV == wgpu::AddressMode::ClampToEdge ? 1.0f : 0.0f;
    impl->nodes[0].storage[3] = options.anisotropy;
    impl->entries.resize(3);
    impl->entries[1].address = { 0, 0, 0 };
    impl->entries[2].address = { 0, 1, 0 };
    std::map<VirtualTileAddress, std::uint32_t> indices{
        { { 0, 0, 0 }, 1 }, { { 0, 1, 0 }, 2 },
    };
    for (const auto& [address, path] : layout.tiles())
    {
        auto index = 1u + (address.u >> address.level);
        for (unsigned int level = 1; level <= address.level; ++level)
        {
            auto shift = address.level - level;
            VirtualTileAddress part{ level, address.u >> shift, address.v >> shift };
            auto found = indices.find(part);
            if (found == indices.end())
            {
                auto child = static_cast<std::uint32_t>(impl->nodes.size());
                indices.emplace(part, child);
                impl->nodes[index].children[(part.v & 1u) * 2 + (part.u & 1u)] = child;
                impl->nodes.emplace_back();
                impl->entries.push_back({ part, {} });
                index = child;
            }
            else
                index = found->second;
        }
        impl->entries[index].path = path;
    }
    if (impl->nodes.size() > context.limits().maxStorageBufferBindingSize / sizeof(VirtualTextureNode))
    {
        error = "Virtual texture tile index exceeds the device's storage buffer binding limit.";
        return nullptr;
    }
    for (std::size_t index = 1; index < impl->nodes.size(); ++index)
    {
        auto address = impl->entries[index].address;
        float vScale = std::ldexp(1.0f, -static_cast<int>(address.level));
        impl->nodes[index].rectangle = { address.u * vScale * 0.5f, address.v * vScale, vScale * 0.5f, vScale };
    }
    impl->texture->m_virtualMapping = uploadBuffer(context, std::as_bytes(std::span(impl->nodes)),
        wgpu::BufferUsage::Storage, error);
    if (impl->texture->m_virtualMapping == nullptr)
        return nullptr;
    return std::unique_ptr<VirtualTexture>(new VirtualTexture(std::move(impl)));
}

const Texture2D& VirtualTexture::texture() const { return *m_impl->texture; }
const std::string& VirtualTexture::error() const { return m_impl->failure; }
bool VirtualTexture::pending() const { return m_impl->inFlight != 0; }
std::size_t VirtualTexture::residentTiles() const
{
    return m_impl->slots.size() - std::ranges::count(m_impl->slots, 0u);
}

bool
VirtualTexture::prepareRegion(const std::array<float, 4>& bounds, unsigned int pixelWidth,
                              unsigned int pixelHeight, std::string& error)
{
    error = m_impl->failure;
    if (!error.empty())
        return false;
    if (pixelWidth == 0 || pixelHeight == 0 || bounds[0] > bounds[2] || bounds[1] > bounds[3] ||
        !std::ranges::all_of(bounds, [](float value) { return std::isfinite(value); }))
    {
        error = "Invalid virtual texture UV bounds.";
        return false;
    }
    auto wrapped = bounds;
    for (unsigned int axis = 0; axis < 2; ++axis)
    {
        auto extent = bounds[axis + 2] - bounds[axis];
        auto start = bounds[axis] - std::floor(bounds[axis]);
        if (extent >= 1 || start + extent > 1)
        {
            wrapped[axis] = 0;
            wrapped[axis + 2] = 1;
        }
        else
        {
            wrapped[axis] = start;
            wrapped[axis + 2] = start + extent;
        }
    }
    float density = 0;
    if (bounds[2] > bounds[0])
        density = pixelWidth * 0.5f / (bounds[2] - bounds[0]);
    if (bounds[3] > bounds[1])
        density = std::max(density, pixelHeight / (bounds[3] - bounds[1]));
    if (density == 0)
        density = std::numeric_limits<float>::max();
    m_impl->visitRegion(1, wrapped, density);
    m_impl->visitRegion(2, wrapped, density);
    return m_impl->submitRequests(error);
}

bool
VirtualTexture::prepare(const std::array<float, 16>& clipFromModel, const std::array<float, 16>& viewFromModel,
                        const std::array<float, 4>& uvTransform, unsigned int width, unsigned int height,
                        std::string& error)
{
    error = m_impl->failure;
    if (!error.empty())
        return false;
    if (width == 0 || height == 0 || uvTransform[0] == 0 || uvTransform[1] == 0 ||
        !std::ranges::all_of(uvTransform, [](float value) { return std::isfinite(value); }))
    {
        error = "Invalid virtual texture visibility parameters.";
        return false;
    }
    Eigen::Map<const Eigen::Matrix4f> clip(clipFromModel.data());
    Eigen::Map<const Eigen::Matrix4f> view(viewFromModel.data());
    if (!clip.allFinite() || !view.allFinite() || std::abs(view.determinant()) < 1e-20f)
    {
        error = "Invalid virtual texture visibility transform.";
        return false;
    }
    Eigen::Vector3f eye = view.inverse().col(3).head<3>();
    m_impl->visit(1, clip, eye, uvTransform, width, height);
    m_impl->visit(2, clip, eye, uvTransform, width, height);
    return m_impl->submitRequests(error);
}

std::size_t
VirtualTexture::drainReady(std::size_t byteBudget)
{
    auto& impl = *m_impl;
    std::size_t bytes = 0;
    bool changed = false;
    while (bytes < byteBudget && impl.failure.empty())
    {
        Impl::Ready ready;
        std::optional<std::uint32_t> slot;
        {
            std::scoped_lock lock(impl.queue->mutex);
            if (impl.queue->ready.empty())
                break;
            slot = impl.slot();
            if (!slot.has_value())
                break;
            ready = std::move(impl.queue->ready.front());
            impl.queue->ready.pop_front();
        }
        changed = true;
        auto& entry = impl.entries[ready.node];
        --impl.inFlight;
        if (!ready.error.empty() || ready.image == nullptr)
        {
            entry.state = Impl::State::Failed;
            impl.failure = ready.error.empty() ? "Virtual texture tile decode failed." : std::move(ready.error);
            break;
        }
        auto width = static_cast<unsigned int>(ready.image->getWidth());
        auto height = static_cast<unsigned int>(ready.image->getHeight());
        if (!impl.growAtlas(std::max(width, height)))
        {
            entry.state = Impl::State::Failed;
            break;
        }
        auto options = impl.options;
        options.mipmaps = entry.address.level == impl.descriptor.baseSplit;
        auto tile = uploadImage(impl.context, *ready.image, options, impl.failure);
        bytes += static_cast<std::size_t>(ready.image->getSize());
        if (tile == nullptr)
        {
            entry.state = Impl::State::Failed;
            break;
        }
        impl.texture->m_hasAlpha |= tile->hasAlpha();
        auto encoder = impl.context.device().CreateCommandEncoder();
        auto levels = tile->texture().GetMipLevelCount();
        for (unsigned int level = 0; level < levels; ++level)
        {
            auto size = impl.slotSize >> level;
            wgpu::TexelCopyTextureInfo source;
            source.texture = tile->texture();
            source.mipLevel = level;
            wgpu::TexelCopyTextureInfo destination;
            destination.texture = impl.texture->texture();
            destination.mipLevel = level;
            destination.origin = { (*slot % impl.grid) * size, ((*slot / impl.grid) % impl.grid) * size,
                                   *slot / (impl.grid * impl.grid) };
            wgpu::Extent3D extent{ std::max(1u, width >> level), std::max(1u, height >> level), 1 };
            encoder.CopyTextureToTexture(&source, &destination, &extent);
        }
        auto commands = encoder.Finish();
        impl.context.queue().Submit(1, &commands);
        entry.state = Impl::State::Resident;
        entry.slot = *slot;
        impl.slots[*slot] = ready.node;
        float scale = 1.0f / impl.grid;
        impl.nodes[ready.node].atlas = { (*slot % impl.grid) * scale, ((*slot / impl.grid) % impl.grid) * scale,
                                        scale, static_cast<float>(levels - 1) };
        impl.nodes[ready.node].storage[0] = *slot / (impl.grid * impl.grid);
        impl.nodes[ready.node].storage[1] = width;
        impl.nodes[ready.node].storage[2] = height;
        changed = true;
    }
    if (changed)
    {
        std::string mappingError;
        impl.texture->m_virtualMapping = uploadBuffer(impl.context, std::as_bytes(std::span(impl.nodes)),
            wgpu::BufferUsage::Storage, mappingError);
        if (!mappingError.empty())
            impl.failure = std::move(mappingError);
    }
    return bytes;
}

void
VirtualTexture::purgeStale(std::uint64_t graceFrames)
{
    auto& impl = *m_impl;
    bool changed = false;
    for (std::size_t index = impl.entries.size(); index-- > 1;)
        if (impl.entries[index].state == Impl::State::Resident &&
            impl.system.currentFrame() - impl.entries[index].lastUsed > graceFrames &&
            !impl.hasResidentDescendant(static_cast<std::uint32_t>(index)))
        {
            impl.evict(static_cast<std::uint32_t>(index));
            changed = true;
        }
    if (changed)
    {
        std::string mappingError;
        impl.texture->m_virtualMapping = uploadBuffer(impl.context, std::as_bytes(std::span(impl.nodes)),
            wgpu::BufferUsage::Storage, mappingError);
        if (!mappingError.empty())
            impl.failure = std::move(mappingError);
    }
}

} // namespace celestia::render::webgpu
