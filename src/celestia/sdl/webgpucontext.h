// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <string>

#include <webgpu/webgpu.h>
#include <celengine/texmanager.h>

class CelestiaCore;
struct ImDrawData;
struct SDL_Window;

namespace celestia::sdl
{

class WebGPUContext
{
public:
    WebGPUContext(SDL_Window*, CelestiaCore&);
    ~WebGPUContext();
    WebGPUContext(const WebGPUContext&) = delete;
    WebGPUContext& operator=(const WebGPUContext&) = delete;

    bool initialize(engine::TextureResolution, std::string& error);
    bool render(ImDrawData*, std::string& error);
    WGPUDevice device() const;
    unsigned int samples() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::sdl
