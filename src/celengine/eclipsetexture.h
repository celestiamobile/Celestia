// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <span>
#include <vector>

#include <celrender/sampledtexture.h>

namespace celestia::engine
{
struct EclipseProfile;

class EclipseTexture
{
public:
    EclipseTexture() = default;
    EclipseTexture(const EclipseTexture&) = delete;
    EclipseTexture& operator=(const EclipseTexture&) = delete;

    using Row = std::shared_ptr<const EclipseProfile>;
    bool bind(std::span<const Row> rows);

private:
    std::unique_ptr<gpu::DataTexture> m_texture;
    std::vector<Row> m_rows;
};
}
