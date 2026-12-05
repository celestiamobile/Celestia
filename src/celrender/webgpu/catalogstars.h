// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <span>
#include <webgpu/webgpu_cpp.h>
#include <celengine/skylabels.h>
#include <celengine/renderflags.h>
#include <celengine/starcolors.h>
#include <celengine/pointstarrenderer.h>

class Observer;
class StarDatabase;
class Star;

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class CatalogStars
{
public:
    struct Options
    {
        float pointRadius{ 1.5f };
        float pointScale{ 1.0f };
        float optimization{ 0.1f };
        float exposure{ 20.0f };
        float atmosphereBrightness{ 1.0f };
        float maxIrradiance{ 500.0f };
        float dimClipFactor{ 10.0f };
        float faintestMagnitude{ 8.0f };
        StarStyle style{ StarStyle::PointSpreadFunction };
        ColorTableType colors{ ColorTableType::SunWhite };
        float saturationMagnitude{ 1.0f };
        float distanceLimit{ StarDistanceLimit };
        engine::detail::LegacyStarResponse legacyResponse(float fovRadians) const;
        float minimumIrradiance(bool linearRendering = true) const;
        bool valid() const;
    };

    explicit CatalogStars(Context&);
    ~CatalogStars();
    CatalogStars(const CatalogStars&) = delete;
    CatalogStars& operator=(const CatalogStars&) = delete;

    bool render(const Observer&, const StarDatabase&, const Options&, RenderTarget&, std::string& error,
                std::span<const Star* const> excluded = {}, bool clear = true, bool collectLabels = false,
                const wgpu::RenderPassEncoder& passOverride = nullptr);
    std::size_t visibleStarCount() const;
    std::span<const engine::StarLabelCandidate> labelCandidates() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
