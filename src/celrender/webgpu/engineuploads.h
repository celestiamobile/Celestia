// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "texture.h"

namespace cmod { class Mesh; }
namespace celestia::engine { class Image; }

namespace celestia::render::webgpu
{

class Context;
class Mesh;

struct MeshPart
{
    std::uint32_t firstIndex;
    std::uint32_t indexCount;
    std::uint32_t materialIndex;
    bool textureCoordinates{ true };
    std::array<float, 4> textureBounds{ 0, 0, 1, 1 };
};

std::unique_ptr<Texture2D> uploadImage(Context&, const engine::Image&,
                                      const Texture2D::Options&, std::string& error);
std::unique_ptr<engine::Image> decompressImage(const engine::Image&, std::string& error);
bool needsDecompression(const engine::Image&, bool compressionSupported);
std::unique_ptr<Mesh> uploadTriangleMesh(Context&, const cmod::Mesh&, std::string& error);
std::unique_ptr<Mesh> uploadTriangleMesh(Context&, const cmod::Mesh&, std::vector<MeshPart>&,
                                       std::string& error);
std::unique_ptr<Mesh> uploadModelMesh(Context&, const cmod::Mesh&, wgpu::PrimitiveTopology,
                                    std::vector<MeshPart>&, std::string& error);

} // namespace celestia::render::webgpu
