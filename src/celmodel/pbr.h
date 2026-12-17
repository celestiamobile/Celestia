#pragma once

#include <compare>
#include <celutil/texhandle.h>

namespace cmod
{
struct MetallicRoughness
{
    float metallic{ 1.0f };
    float roughness{ 1.0f };
    float normalScale{ 1.0f };
    float occlusionStrength{ 1.0f };
    float alphaCutoff{ -1.0f };
    bool blend{ false };
    bool doubleSided{ false };
    bool unlit{ false };
    int secondaryUV{};
    celestia::util::TextureHandle metallicRoughnessMap{ celestia::util::TextureHandle::Invalid };
    celestia::util::TextureHandle occlusionMap{ celestia::util::TextureHandle::Invalid };
    auto operator<=>(const MetallicRoughness&) const = default;
};
}
