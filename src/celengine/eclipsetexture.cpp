// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "eclipsetexture.h"

#include "eclipse.h"

namespace celestia::engine
{
bool EclipseTexture::bind(std::span<const Row> rows)
{
    if (rows.empty())
        return false;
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
} // namespace celestia::engine
