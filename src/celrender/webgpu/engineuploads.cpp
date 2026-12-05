// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "engineuploads.h"

#include <algorithm>
#include <bit>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <limits>

#include <celimage/image.h>
#include <celimage/pixelformat.h>
#include <celmodel/mesh.h>

#include "context.h"
#include "mesh.h"

namespace celestia::render::webgpu
{

namespace
{

bool bc1HasTransparency(const engine::Image& image)
{
    for (int level = 0; level < image.getMipLevelCount(); ++level)
    {
        const auto* data = image.getMipLevel(level);
        for (int offset = 0; offset < image.getMipLevelSize(level); offset += 8)
        {
            unsigned int a = std::to_integer<unsigned int>(data[offset]) |
                             (std::to_integer<unsigned int>(data[offset + 1]) << 8);
            unsigned int b = std::to_integer<unsigned int>(data[offset + 2]) |
                             (std::to_integer<unsigned int>(data[offset + 3]) << 8);
            unsigned int indices = 0;
            for (unsigned int i = 0; i < 4; ++i)
                indices |= std::to_integer<unsigned int>(data[offset + 4 + i]) << (i * 8);
            if (a <= b && (indices & (indices >> 1) & 0x55555555u) != 0)
                return true;
        }
    }
    return false;
}

} // namespace

bool
needsDecompression(const engine::Image& image, bool compressionSupported)
{
    using engine::PixelFormat;
    bool bc1 = image.getFormat() == PixelFormat::DXT1 || image.getFormat() == PixelFormat::DXT1_sRGBA;
    return image.isCompressed() &&
        (!compressionSupported || image.getWidth() % 4 != 0 || image.getHeight() % 4 != 0 ||
         (bc1 && bc1HasTransparency(image)));
}

std::unique_ptr<Texture2D>
uploadImage(Context& context, const engine::Image& image, const Texture2D::Options& options,
             std::string& error)
{
    using engine::PixelFormat;
    error.clear();
    if (!image.isValid() || image.getWidth() <= 0 || image.getHeight() <= 0 ||
        static_cast<unsigned int>(image.getWidth()) > context.limits().maxTextureDimension2D ||
        static_cast<unsigned int>(image.getHeight()) > context.limits().maxTextureDimension2D ||
        image.getMipLevelCount() <= 0 ||
        static_cast<unsigned int>(image.getMipLevelCount()) >
            std::bit_width(static_cast<unsigned int>(std::max(image.getWidth(), image.getHeight()))))
    {
        error = "WebGPU image upload requires a valid image.";
        return nullptr;
    }
    auto format = image.getFormat();
    if (image.isCompressed())
    {
        // Celestia's DXT1 assets use opaque RGB, unlike WebGPU's BC1 RGBA format.
        if (needsDecompression(image, context.device().HasFeature(wgpu::FeatureName::TextureCompressionBC)))
        {
            auto decoded = decompressImage(image, error);
            return decoded == nullptr ? nullptr : uploadImage(context, *decoded, options, error);
        }
        wgpu::TextureFormat compressed;
        switch (format)
        {
        case PixelFormat::DXT1:
        case PixelFormat::DXT1_sRGBA:
            compressed = options.sRGB ? wgpu::TextureFormat::BC1RGBAUnormSrgb : wgpu::TextureFormat::BC1RGBAUnorm;
            break;
        case PixelFormat::DXT3:
        case PixelFormat::DXT3_sRGBA:
            compressed = options.sRGB ? wgpu::TextureFormat::BC2RGBAUnormSrgb : wgpu::TextureFormat::BC2RGBAUnorm;
            break;
        case PixelFormat::DXT5:
        case PixelFormat::DXT5_sRGBA:
            compressed = options.sRGB ? wgpu::TextureFormat::BC3RGBAUnormSrgb : wgpu::TextureFormat::BC3RGBAUnorm;
            break;
        case PixelFormat::BC7:
        case PixelFormat::BC7_sRGBA:
            compressed = options.sRGB ? wgpu::TextureFormat::BC7RGBAUnormSrgb : wgpu::TextureFormat::BC7RGBAUnorm;
            break;
        default:
            error = "Unsupported WebGPU compressed image format.";
            return nullptr;
        }
        std::vector<std::span<const std::byte>> levels;
        for (int level = 0; level < image.getMipLevelCount(); ++level)
            levels.emplace_back(image.getMipLevel(level), image.getMipLevelSize(level));
        return Texture2D::createCompressed(context, image.getWidth(), image.getHeight(), compressed,
                                            levels, options, error);
    }
    bool rgb = format == PixelFormat::RGB || format == PixelFormat::RGB8 ||
               format == PixelFormat::sRGB || format == PixelFormat::sRGB8;
    bool rgba = format == PixelFormat::RGBA || format == PixelFormat::RGBA8 ||
                format == PixelFormat::sRGBA || format == PixelFormat::sRGBA8;
    bool bgr = format == PixelFormat::BGR;
    bool bgra = format == PixelFormat::BGRA || format == PixelFormat::BGRA8;
    bool luminance = format == PixelFormat::Luminance || format == PixelFormat::sLuminance;
    bool luminanceAlpha = format == PixelFormat::LumAlpha || format == PixelFormat::sLumAlpha;
    bool red = format == PixelFormat::R8 || format == PixelFormat::sR8;
    bool redGreen = format == PixelFormat::RG8 || format == PixelFormat::sRG8;
    bool alpha = format == PixelFormat::Alpha;
    if (!rgb && !rgba && !bgr && !bgra && !luminance && !luminanceAlpha && !red && !redGreen && !alpha)
    {
        error = "Unsupported WebGPU image pixel format.";
        return nullptr;
    }
    std::vector<std::vector<std::byte>> mipPixels(options.mipmaps ? image.getMipLevelCount() : 1);
    std::vector<std::span<const std::byte>> levels;
    auto components = static_cast<std::size_t>(image.getComponents());
    for (std::size_t level = 0; level < mipPixels.size(); ++level)
    {
        auto width = std::max(1, image.getWidth() >> level);
        auto height = std::max(1, image.getHeight() >> level);
        auto& pixels = mipPixels[level];
        pixels.resize(static_cast<std::size_t>(width) * height * 4);
        const auto* source = image.getMipLevel(static_cast<int>(level));
        auto pitch = image.getMipLevelSize(static_cast<int>(level)) / height;
        for (int y = 0; y < height; ++y)
        {
            const auto* row = source + static_cast<std::size_t>(y) * pitch;
            for (int x = 0; x < width; ++x)
            {
                const auto* input = row + x * components;
                auto* output = pixels.data() + (static_cast<std::size_t>(y) * width + x) * 4;
                output[0] = bgr || bgra ? input[2] : alpha ? std::byte{ 255 } : input[0];
                output[1] = luminance || luminanceAlpha ? input[0]
                            : alpha ? std::byte{ 255 } : red ? std::byte{ 0 } : input[1];
                output[2] = bgr || bgra ? input[0]
                            : luminance || luminanceAlpha ? input[0]
                            : alpha ? std::byte{ 255 } : red || redGreen ? std::byte{ 0 } : input[2];
                output[3] = rgba || bgra ? input[3]
                            : luminanceAlpha ? input[1] : alpha ? input[0] : std::byte{ 255 };
            }
        }
        levels.emplace_back(pixels);
    }
    return Texture2D::createMipmapped(context, image.getWidth(), image.getHeight(), levels, options, error);
}

namespace
{

std::unique_ptr<Mesh>
uploadMesh(Context& context, const cmod::Mesh& source, std::vector<MeshPart>* parts,
             wgpu::PrimitiveTopology topology, bool modelPrimitives, std::string& error)
{
    error.clear();
    const auto& description = source.getVertexDescription();
    const auto& position = description.getAttribute(cmod::VertexAttributeSemantic::Position);
    const auto& normal = description.getAttribute(cmod::VertexAttributeSemantic::Normal);
    const auto& uv = description.getAttribute(cmod::VertexAttributeSemantic::Texture0);
    const auto& color = description.getAttribute(cmod::VertexAttributeSemantic::Color0);
    const auto& pointSize = description.getAttribute(cmod::VertexAttributeSemantic::PointSize);
    if (!description.validate() || position.format != cmod::VertexAttributeFormat::Float3 ||
        (normal.format != cmod::VertexAttributeFormat::Float3 &&
         normal.format != cmod::VertexAttributeFormat::InvalidFormat) ||
        (uv.format != cmod::VertexAttributeFormat::InvalidFormat &&
         (uv.format < cmod::VertexAttributeFormat::Float1 || uv.format > cmod::VertexAttributeFormat::Float4)) ||
        (pointSize.format != cmod::VertexAttributeFormat::InvalidFormat &&
         pointSize.format != cmod::VertexAttributeFormat::Float1) ||
        (color.format != cmod::VertexAttributeFormat::InvalidFormat &&
         color.format != cmod::VertexAttributeFormat::Float3 &&
         color.format != cmod::VertexAttributeFormat::Float4 &&
         color.format != cmod::VertexAttributeFormat::UByte4) || source.getGroupCount() == 0)
    {
        error = "WebGPU meshes require float positions, optional float normals/UVs/point sizes, and supported colors.";
        return nullptr;
    }
    std::vector<MeshVertex> vertices(source.getVertexCount());
    auto stride = source.getVertexStrideWords();
    for (std::size_t i = 0; i < vertices.size(); ++i)
    {
        const auto* data = source.getVertexData() + i * stride;
        auto& vertex = vertices[i];
        for (std::size_t component = 0; component < 3; ++component)
        {
            vertex.position[component] = std::bit_cast<float>(data[position.offsetWords + component]);
            vertex.normal[component] = normal.format == cmod::VertexAttributeFormat::Float3
                ? std::bit_cast<float>(data[normal.offsetWords + component]) : (component == 2 ? 1.0f : 0.0f);
        }
        for (std::size_t component = 0; component < 2; ++component)
            vertex.uv[component] = component < cmod::VertexAttribute::getFormatSizeWords(uv.format)
                ? std::bit_cast<float>(data[uv.offsetWords + component]) : 0.0f;
        if (color.format == cmod::VertexAttributeFormat::UByte4)
        {
            auto channels = std::bit_cast<std::array<unsigned char, 4>>(data[color.offsetWords]);
            for (std::size_t component = 0; component < 4; ++component)
                vertex.color[component] = static_cast<float>(channels[component]) / 255.0f;
        }
        else if (color.format == cmod::VertexAttributeFormat::Float3 ||
                 color.format == cmod::VertexAttributeFormat::Float4)
        {
            auto count = color.format == cmod::VertexAttributeFormat::Float3 ? 3u : 4u;
            for (std::size_t component = 0; component < count; ++component)
                vertex.color[component] = std::bit_cast<float>(data[color.offsetWords + component]);
        }
    }
    std::vector<std::uint32_t> indices;
    auto material = source.getGroup(0)->materialIndex;
    for (unsigned int groupIndex = 0; groupIndex < source.getGroupCount(); ++groupIndex)
    {
        const auto& group = *source.getGroup(groupIndex);
        bool line = group.prim == cmod::PrimitiveGroupType::LineList || group.prim == cmod::PrimitiveGroupType::LineStrip;
        if (modelPrimitives && line != (topology == wgpu::PrimitiveTopology::LineList))
            continue;
        if (parts == nullptr && group.materialIndex != material)
        {
            error = "WebGPU triangle mesh upload requires a single material.";
            return nullptr;
        }
        auto firstIndex = static_cast<std::uint32_t>(indices.size());
        if (modelPrimitives && group.prim == cmod::PrimitiveGroupType::LineList)
        {
            if (group.indices.size() % 2 != 0)
            {
                error = "WebGPU line list has an incomplete segment.";
                return nullptr;
            }
            indices.insert(indices.end(), group.indices.begin(), group.indices.end());
        }
        else if (modelPrimitives && group.prim == cmod::PrimitiveGroupType::LineStrip)
        {
            for (std::size_t i = 1; i < group.indices.size(); ++i)
                indices.insert(indices.end(), { group.indices[i - 1], group.indices[i] });
        }
        else if (modelPrimitives &&
                 (group.prim == cmod::PrimitiveGroupType::PointList || group.prim == cmod::PrimitiveGroupType::SpriteList))
        {
            const std::array<std::array<float, 2>, 4> corners{{
                { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
            }};
            bool worldSize = pointSize.format == cmod::VertexAttributeFormat::Float1;
            for (auto index : group.indices)
            {
                if (index >= source.getVertexCount() ||
                    vertices.size() > std::numeric_limits<std::uint32_t>::max() - 4u ||
                    (vertices.size() + 4) > context.limits().maxBufferSize / sizeof(MeshVertex) ||
                    (indices.size() + 6) > context.limits().maxBufferSize / sizeof(std::uint32_t))
                {
                    error = "Invalid or oversized WebGPU sprite group.";
                    return nullptr;
                }
                float size = worldSize ? std::bit_cast<float>(source.getVertexData()[index * stride + pointSize.offsetWords]) : 1;
                auto first = static_cast<std::uint32_t>(vertices.size());
                for (const auto& corner : corners)
                {
                    auto vertex = vertices[index];
                    vertex.uv = { (corner[0] + 1) * 0.5f, (1 - corner[1]) * 0.5f };
                    vertex.billboard = { corner[0], corner[1], size, worldSize ? 2.0f : 1.0f };
                    vertices.push_back(vertex);
                }
                indices.insert(indices.end(), { first, first + 1, first + 2, first + 2, first + 1, first + 3 });
            }
        }
        else if (group.prim == cmod::PrimitiveGroupType::TriList)
        {
            if (group.indices.size() % 3 != 0)
            {
                error = "WebGPU triangle list has an incomplete triangle.";
                return nullptr;
            }
            indices.insert(indices.end(), group.indices.begin(), group.indices.end());
        }
        else if (group.prim == cmod::PrimitiveGroupType::TriStrip ||
                 group.prim == cmod::PrimitiveGroupType::TriFan)
        {
            for (std::size_t i = 2; i < group.indices.size(); ++i)
            {
                auto a = group.prim == cmod::PrimitiveGroupType::TriFan ? group.indices[0]
                         : group.indices[i % 2 == 0 ? i - 2 : i - 1];
                auto b = group.prim == cmod::PrimitiveGroupType::TriFan ? group.indices[i - 1]
                         : group.indices[i % 2 == 0 ? i - 1 : i - 2];
                auto c = group.indices[i];
                if (a != b && b != c && a != c)
                    indices.insert(indices.end(), { a, b, c });
            }
        }
        else
        {
            error = "Unsupported WebGPU mesh primitive group.";
            return nullptr;
        }
        if (parts != nullptr && indices.size() > firstIndex)
        {
            std::array<float, 4> bounds{
                std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
            };
            for (std::size_t offset = firstIndex; offset < indices.size(); ++offset)
            {
                if (indices[offset] >= vertices.size())
                {
                    error = "Invalid WebGPU mesh vertex index.";
                    return nullptr;
                }
                const auto& coordinate = vertices[indices[offset]].uv;
                for (std::size_t axis = 0; axis < 2; ++axis)
                {
                    bounds[axis] = std::min(bounds[axis], coordinate[axis]);
                    bounds[axis + 2] = std::max(bounds[axis + 2], coordinate[axis]);
                }
            }
            parts->push_back({ firstIndex, static_cast<std::uint32_t>(indices.size() - firstIndex),
                               group.materialIndex,
                               uv.format != cmod::VertexAttributeFormat::InvalidFormat ||
                               ((group.prim == cmod::PrimitiveGroupType::SpriteList ||
                                 group.prim == cmod::PrimitiveGroupType::PointList) &&
                                pointSize.format == cmod::VertexAttributeFormat::Float1), bounds });
        }
    }
    return Mesh::create(context, vertices, indices, error, topology);
}

} // namespace

std::unique_ptr<Mesh>
uploadTriangleMesh(Context& context, const cmod::Mesh& source, std::string& error)
{
    return uploadMesh(context, source, nullptr, wgpu::PrimitiveTopology::TriangleList, false, error);
}

std::unique_ptr<Mesh>
uploadTriangleMesh(Context& context, const cmod::Mesh& source, std::vector<MeshPart>& parts,
                     std::string& error)
{
    parts.clear();
    auto result = uploadMesh(context, source, &parts, wgpu::PrimitiveTopology::TriangleList, false, error);
    if (result == nullptr)
        parts.clear();
    return result;
}

std::unique_ptr<Mesh>
uploadModelMesh(Context& context, const cmod::Mesh& source, wgpu::PrimitiveTopology topology,
                  std::vector<MeshPart>& parts, std::string& error)
{
    parts.clear();
    auto result = uploadMesh(context, source, &parts, topology, true, error);
    if (result == nullptr)
        parts.clear();
    return result;
}

} // namespace celestia::render::webgpu
