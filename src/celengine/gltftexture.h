#pragma once

#include <compare>
#include <memory>
#include <celrender/sampledtexture.h>
#include <celutil/filetype.h>

namespace celestia::engine
{
class Image;
struct TextureInfo;
using MeshSampler = gpu::Sampler;
struct GltfTextureOptions
{
    MeshSampler sampler;
    ContentType type{ ContentType::Unknown };
    auto operator<=>(const GltfTextureOptions&) const = default;
};
std::unique_ptr<Image> decodeGltfImage(const TextureInfo&);
std::unique_ptr<Image> fitMeshTexture(std::unique_ptr<Image>, int maxSize);
}
