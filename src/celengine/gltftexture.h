#pragma once

#include <compare>
#include <memory>
#include <celutil/filetype.h>

namespace celestia::engine
{
class Image;
struct TextureInfo;
struct MeshSampler
{
    int wrapS{};
    int wrapT{};
    int minFilter{};
    int magFilter{};
    auto operator<=>(const MeshSampler&) const = default;
};
struct GltfTextureOptions
{
    MeshSampler sampler;
    ContentType type{ ContentType::Unknown };
    auto operator<=>(const GltfTextureOptions&) const = default;
};
std::unique_ptr<Image> decodeGltfImage(const TextureInfo&);
std::unique_ptr<Image> fitMeshTexture(std::unique_ptr<Image>, int maxSize);
}
