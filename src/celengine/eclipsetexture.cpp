// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "eclipsetexture.h"

#include "eclipse.h"
#include <algorithm>
#include <iterator>
#include <celrender/commandencoder.h>

namespace celestia::engine
{
const gpu::DataTexture* EclipseTexture::findProfiles(std::span<const Row> rows)
{
    // Keep immutable sets while their CPU profiles live. Queue writes must
    // not replace profiles used by earlier draws in the same pass.
    std::erase_if(m_profiles, [](const ProfileSet& set)
    {
        return std::ranges::any_of(set.sources, [](const auto& s) { return s.profile.expired(); });
    });
    const auto count = std::ranges::count_if(rows, [](const Row& row) { return row != nullptr; });
    if (count == 0)
        return nullptr;
    for (const auto& set : m_profiles)
    {
        if (std::ssize(set.sources) == count && std::ranges::all_of(set.sources, [&](const auto& s)
            {
                return s.row < rows.size() && s.profile.lock() == rows[s.row];
            }))
            return set.texture.get();
    }

    auto& set = m_profiles.emplace_back();
    std::vector<gpu::DataTexture::Region> regions;
    for (unsigned int i = 0; i < rows.size(); ++i)
    {
        if (!rows[i])
            continue;
        set.sources.push_back({ i, rows[i] });
        regions.push_back({ 0, static_cast<int>(i), EclipseProfileSize, 1,
                            std::as_bytes(std::span(rows[i]->pixels)) });
    }
    set.texture = m_device.createDataTexture(gpu::DataTexture::Format::RGBA32F, EclipseProfileSize,
                                             regions.back().y + 1, {}, regions);
    // Geometric shadows need a valid binding even after the CPU profile expires.
    if (!m_texture)
        m_texture = set.texture;
    return set.texture.get();
}

bool EclipseTexture::bind(std::span<const Row> rows)
{
    if (rows.empty())
        return false;
    if (m_device.requiresExplicitPasses())
    {
        m_selected = findProfiles(rows);
        if (m_selected)
            return true;
        if (!m_texture && !m_triedFallback)
        {
            m_texture = m_device.createDataTexture(gpu::DataTexture::Format::RGBA32F, 1, 1, {});
            m_triedFallback = true;
        }
        return false;
    }
    if (!m_texture || m_rows.size() != rows.size())
    {
        gpu::Sampler sampler;
        sampler.minFilter = sampler.magFilter = gpu::Sampler::Filter::Nearest;
        m_texture = m_device.createDataTexture(gpu::DataTexture::Format::RGBA32F, EclipseProfileSize,
                                             static_cast<int>(rows.size()), sampler);
        if (!m_texture)
            return false;
        m_rows.assign(rows.size(), nullptr);
    }
    auto active = gpu::TextureSlot::current();
    m_texture->bind(EclipseTextureUnit);
    for (unsigned int row = 0; row < rows.size(); ++row)
    {
        if (!rows[row] || m_rows[row] == rows[row])
            continue;
        m_texture->update({ 0, static_cast<int>(row), EclipseProfileSize, 1,
                            std::as_bytes(std::span(rows[row]->pixels)) });
        m_rows[row] = rows[row];
    }
    active.select();
    return true;
}

bool EclipseTexture::bind(gpu::RenderPassEncoder& pass) const
{
    const auto* texture = m_selected ? m_selected : m_texture.get();
    return !m_device.requiresExplicitPasses() || (texture && pass.setDataTexture(*texture));
}
} // namespace celestia::engine
