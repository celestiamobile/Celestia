// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include "sprites.h"
#include "texture.h"

namespace celestia::render::webgpu
{

class RenderTarget;

class LegacyStars
{
public:
    explicit LegacyStars(Context& context) : m_context(context), m_pipeline(context) {}
    bool draw(const wgpu::RenderPassEncoder&, std::span<const SpriteInstance> points,
              std::span<const SpriteInstance> glows, const std::array<float, 16>& clipFromWorld,
              bool basicPoints, const RenderTarget&, std::string& error);

private:
    Context& m_context;
    SpritePipeline m_pipeline;
    std::unique_ptr<Texture2D> m_disc, m_glare, m_white;
    unsigned int m_samples{ 0 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
};

} // namespace celestia::render::webgpu
