// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <span>
#include <vector>

#include <celrender/device.h>

namespace celestia::engine
{
struct EclipseProfile;

class EclipseTexture
{
public:
    explicit EclipseTexture(gpu::Device& device) : m_device(device) {}
    EclipseTexture(const EclipseTexture&) = delete;
    EclipseTexture& operator=(const EclipseTexture&) = delete;

    using Row = std::shared_ptr<const EclipseProfile>;
    bool bind(std::span<const Row> rows);

private:
    gpu::Device& m_device;
    std::unique_ptr<gpu::DataTexture> m_texture;
    std::vector<Row> m_rows;
};
}
