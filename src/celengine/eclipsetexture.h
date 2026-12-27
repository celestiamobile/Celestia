// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <span>
#include <vector>

#include <celrender/device.h>

namespace celestia::gpu { class RenderPassEncoder; }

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
    bool bind(gpu::RenderPassEncoder&) const;

private:
    const gpu::DataTexture* findProfiles(std::span<const Row>);

    gpu::Device& m_device;
    std::shared_ptr<gpu::DataTexture> m_texture;
    std::vector<Row> m_rows;
    struct ProfileSet
    {
        struct Source
        {
            unsigned int row;
            std::weak_ptr<const EclipseProfile> profile;
        };
        std::vector<Source> sources;
        std::shared_ptr<gpu::DataTexture> texture;
    };
    std::vector<ProfileSet> m_profiles;
    const gpu::DataTexture* m_selected{};
    bool m_triedFallback{};
};
}
