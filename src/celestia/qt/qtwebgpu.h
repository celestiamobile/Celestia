// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <map>
#include <string>
#include <optional>

#include <QImage>
#include <QtGui/qwindowdefs.h>

#include <celengine/texmanager.h>

class CelestiaCore;
namespace celestia { struct WindowMetrics; }

namespace celestia::qt
{

class WebGpuWidgetRenderer
{
public:
    explicit WebGpuWidgetRenderer(CelestiaCore&);
    ~WebGpuWidgetRenderer();
    bool initialize(WId, engine::TextureResolution, std::string& error,
                    std::optional<bool> linearRendering = std::nullopt);
    bool render(const WindowMetrics&, double devicePixelRatio, std::string& error);
    QImage grabFramebuffer(std::string& error);
    void getInfo(std::map<std::string, std::string>&) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::qt
