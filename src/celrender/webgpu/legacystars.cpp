// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "legacystars.h"

#include <utility>

#include <celengine/startexture.h>
#include "context.h"
#include "engineuploads.h"
#include "rendertarget.h"

namespace celestia::render::webgpu
{

bool LegacyStars::draw(const wgpu::RenderPassEncoder& pass, std::span<const SpriteInstance> points,
                        std::span<const SpriteInstance> glows, const std::array<float, 16>& clipFromWorld,
                        bool basicPoints, const RenderTarget& target, std::string& error)
{
    error.clear();
    if (points.empty() && glows.empty())
        return true;
    if (m_samples != target.samples() || m_format != target.format())
    {
        SpritePipeline::Options options;
        options.colorFormat = target.format();
        options.samples = target.samples();
        options.depthTest = true;
        options.additive = true;
        if (!m_pipeline.initialize(options, error))
            return false;
        m_samples = target.samples();
        m_format = target.format();
    }
    if (m_disc == nullptr)
    {
        Texture2D::Options options;
        options.addressU = options.addressV = wgpu::AddressMode::ClampToEdge;
        auto disc = uploadImage(m_context, engine::buildLegacyStarTexture(false), options, error);
        if (disc == nullptr)
            return false;
        auto glare = uploadImage(m_context, engine::buildLegacyStarTexture(true), options, error);
        if (glare == nullptr)
            return false;
        options.mipmaps = false;
        const std::array<std::byte, 4> white{ std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } };
        auto solid = Texture2D::create(m_context, 1, 1, white, options, error);
        if (solid == nullptr)
            return false;
        m_disc = std::move(disc);
        m_glare = std::move(glare);
        m_white = std::move(solid);
    }
    SpritePipeline::Parameters parameters;
    parameters.clipFromView = clipFromWorld;
    parameters.raster = { static_cast<float>(target.width()), static_cast<float>(target.height()), 0, 0 };
    if (!glows.empty())
    {
        auto batch = SpriteBatch::create(m_context, glows, error);
        if (batch == nullptr || !m_pipeline.draw(pass, *batch, batch->size(), *m_glare, parameters, error))
            return false;
    }
    if (!points.empty())
    {
        parameters.raster[2] = basicPoints ? 1 : 0;
        auto batch = SpriteBatch::create(m_context, points, error);
        if (batch == nullptr || !m_pipeline.draw(pass, *batch, batch->size(), basicPoints ? *m_white : *m_disc, parameters, error))
            return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
