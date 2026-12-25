// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "context.h"
#include <celrender/device.h>

namespace celestia::webgpu
{

// Single-sample passes; not yet a device for the full scene renderer.
std::unique_ptr<gpu::Device> createDevice(const Context&);
wgpu::Texture colorTexture(const gpu::RenderTarget&);
std::unique_ptr<gpu::RenderTarget> configureSurface(gpu::Device&, const wgpu::Surface&, unsigned int width,
                                                    unsigned int height, wgpu::SurfaceGetCurrentTextureStatus&);

} // namespace celestia::webgpu
