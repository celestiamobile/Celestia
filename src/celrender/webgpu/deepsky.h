// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <span>

#include <Eigen/Core>
#include <celengine/skylabels.h>
#include <webgpu/webgpu_cpp.h>

class DSODatabase;
class Nebula;
class Observer;

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class DeepSky
{
public:
    using NebulaDraw = std::function<bool(const Nebula&, const Eigen::Vector3f&, double,
                                          const wgpu::RenderPassEncoder&, std::string&)>;

    struct Options
    {
        bool showGalaxies{ true };
        bool showGlobulars{ true };
        bool showNebulae{ true };
        float faintestMagnitude{ 8.0f };
        float faintestAt45Degrees{ 8.0f };
        float distanceLimit{ 1.0e11f };
        float screenDpi{ 96.0f };
    };

    explicit DeepSky(Context&);
    ~DeepSky();
    DeepSky(const DeepSky&) = delete;
    DeepSky& operator=(const DeepSky&) = delete;

    bool render(const Observer&, const DSODatabase&, const Options&, const RenderTarget&, std::string& error,
                bool clear = true, const NebulaDraw& drawNebula = {}, bool collectLabels = false,
                const wgpu::RenderPassEncoder& passOverride = nullptr);
    std::size_t visibleGalaxyCount() const;
    std::size_t visibleGlobularCount() const;
    std::size_t visibleNebulaCount() const;
    std::span<const engine::DeepSkyLabelCandidate> labelCandidates() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
