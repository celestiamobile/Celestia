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

#include <celengine/starcolors.h>
#include <celengine/texmanager.h>

#include "catalogstars.h"
#include "bodyparameters.h"
#include "annotations.h"
#include "deepsky.h"
#include "skylines.h"
#include "orbits.h"

class Observer;
class Renderer;
class Universe;
namespace celestia::engine
{
class TexturePaths;
class GeometryManager;
class ResourceSystem;
}

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class Scene
{
public:
    struct Options
    {
        void applyRendererSettings(const Renderer&, float faintestMagnitude, const Selection&, double realTime);
        CatalogStars::Options stars;
        float solarSystemDistance{ 1.0f };
        bool showStars{ true };
        bool showBodies{ true };
        BodyClassification bodyMask{ ~BodyClassification::EmptyMask };
        bool showClouds{ true };
        bool showNightMaps{ true };
        bool showCloudShadows{ true };
        bool showRings{ true };
        bool showAtmospheres{ true };
        bool showEclipseShadows{ true };
        bool showRingShadows{ true };
        bool showCometTails{ true };
        bool showPlanetPoints{ true };
        bool showReferenceMarks{ true };
        bool asynchronousTextures{ false };
        unsigned int textureAnisotropy{ 1 };
        bool externalResourceFrame{ false };
        std::size_t virtualTextureBudgetBytes{ 128 * 1024 * 1024 };
        float distanceToScreen{ 400.0f };
        ScatteringSettings scattering;
        SkyLines::Options skyLines;
        ColorTableType starColors{ ColorTableType::SunWhite };
        float tintSaturation{ 1.0f };
        float ambientLight{ 0 };
        engine::TextureResolution textureResolution{ engine::TextureResolution::medres };
        bool showPlanetshine{ true };
        DeepSky::Options deepSky;
        OrbitRenderer::Options orbits;
        Annotations::Options annotations;
    };

    explicit Scene(Context&);
    Scene(Context&, std::shared_ptr<engine::GeometryManager>, std::shared_ptr<engine::ResourceSystem>);
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    bool render(const Observer&, const Universe&, const engine::TexturePaths&,
                const Options&, RenderTarget&, std::string& error);
    bool renderAnnotations(const Observer&, const RenderTarget& sceneDepth,
                           const RenderTarget& display, std::string& error);
    bool preloadTexture(const engine::TexturePaths&, util::TextureHandle, engine::TextureResolution,
                        bool clampU, std::string& error);
    std::size_t visibleStarCount() const;
    std::size_t visibleBodyCount() const;
    std::size_t visibleGalaxyCount() const;
    std::size_t visibleGlobularCount() const;
    std::size_t visibleNebulaCount() const;
    std::size_t visibleOrbitCount() const;
    std::size_t visibleBodyLabelCount() const;
    std::size_t visibleMarkerCount() const;
    std::size_t visibleSkyLabelCount() const;
    std::size_t visibleSelectionCount() const;
    std::size_t visibleLocationLabelCount() const;
    std::size_t visibleReferenceMarkCount() const;
    bool hasAnnotations() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
