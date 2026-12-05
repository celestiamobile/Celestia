// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <celengine/bodylabels.h>
#include <celengine/depthpartition.h>
#include <celengine/skylabels.h>

class Observer;
class Universe;

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class Annotations
{
public:
    struct Options
    {
        RenderLabels mode{ RenderLabels::NoLabels };
        std::vector<std::filesystem::path> fonts;
        int screenDpi{ 96 };
        float textScale{ 1 };
        bool rightToLeft{ false };
        float minimumOrbitSize{ 20 };
        engine::RendererColors colors{ engine::RendererColors::defaults() };
        bool showMarkers{ false };
        double realTime{ 0 };
        float starFaintestMagnitude{ 8 };
        float deepSkyFaintestMagnitude{ 8 };
        Selection selection;
        bool showSelection{ false };
        bool showSelectionPointer{ true };
        float minimumFeatureSize{ 20 };
    };

    explicit Annotations(Context&);
    ~Annotations();
    bool prepare(const Observer&, const Universe&, std::span<const RenderListEntry>, const Options&,
                  const RenderTarget&, std::string& error,
                  std::span<const engine::StarLabelCandidate> stars = {},
                  std::span<const engine::DeepSkyLabelCandidate> deepSky = {},
                  std::span<const engine::BodyLabel> referenceLabels = {});
    bool render(const Observer&, std::span<const engine::DepthBufferPartition>, const RenderTarget& depth,
                 const RenderTarget& display, std::string& error);
    std::optional<float> nearestZ() const;
    bool empty() const;
    std::size_t count() const;
    std::size_t markerCount() const;
    std::size_t skyLabelCount() const;
    std::size_t selectionCount() const;
    std::size_t locationCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
