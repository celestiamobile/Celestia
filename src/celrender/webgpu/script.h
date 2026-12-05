// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <map>
#include <tuple>

#include <celengine/scriptgraphics.h>
#include "context.h"

namespace celestia::render::webgpu
{

class RenderTarget;

bool setScriptScissor(const wgpu::RenderPassEncoder&, const engine::ScriptGraphics::Clip&, const RenderTarget&);

class ScriptPipeline
{
public:
    struct Sampling
    {
        std::array<unsigned int, 4> address{};
        std::array<unsigned int, 4> filtering{ 1, 1, 1, 1 };
    };
    explicit ScriptPipeline(Context& context) : m_context(context) {}
    bool draw(engine::ScriptGraphics::Primitive, std::span<const engine::ScriptGraphics::Vertex>,
              const engine::ScriptGraphics::Parameters&, const wgpu::TextureView&, const wgpu::Sampler&,
              const Sampling&, const engine::ScriptGraphics::Clip&, const RenderTarget&, std::string& error);

private:
    using Key = std::tuple<wgpu::TextureFormat, unsigned int, bool,
                           engine::ScriptGraphics::Blend, engine::ScriptGraphics::Blend>;
    Context& m_context;
    std::map<Key, wgpu::RenderPipeline> m_pipelines;
};

} // namespace celestia::render::webgpu
