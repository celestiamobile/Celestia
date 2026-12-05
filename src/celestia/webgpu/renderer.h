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
#include <optional>

#include <celengine/texmanager.h>

class CelestiaCore;
namespace celestia { struct WindowMetrics; }

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;
struct DisplayMapping;

class CoreRenderer
{
public:
    struct Statistics
    {
        std::size_t bodies{ 0 };
        std::size_t stars{ 0 };
        std::size_t galaxies{ 0 };
        std::size_t globulars{ 0 };
        std::size_t nebulae{ 0 };
        std::size_t orbits{ 0 };
    };

    CoreRenderer(Context&, CelestiaCore&);
    ~CoreRenderer();
    CoreRenderer(const CoreRenderer&) = delete;
    CoreRenderer& operator=(const CoreRenderer&) = delete;

    bool initialize(engine::TextureResolution, std::string& error,
                    std::optional<bool> linearRendering = std::nullopt);
    bool render(const WindowMetrics&, std::string& error);
    void setSelectionAnnotationsEnabled(bool);
    const RenderTarget& output() const;
    DisplayMapping outputMapping() const;
    const Statistics& statistics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu
