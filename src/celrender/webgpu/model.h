// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <string>

#include "mesh.h"

namespace cmod { class Model; struct Material; }
namespace celestia::engine { class TexturePaths; }

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;
class TextureCache;

class Model
{
public:
    static std::unique_ptr<Model> create(Context&, const cmod::Model&, std::string& error);
    ~Model();
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;

    bool draw(const wgpu::RenderPassEncoder&, const RenderTarget&, TextureCache&,
              const engine::TexturePaths&, const LitMeshPipeline::Parameters&,
              bool translucentPass, std::string& error, const Texture2D* ringShadow = nullptr,
              const cmod::Material* linearMaterialOverride = nullptr);

private:
    struct Impl;
    explicit Model(Context&);
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
