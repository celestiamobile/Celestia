// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/device.h>

namespace celestia::d3d12
{

// Offscreen renderer (single-sample or 4x MSAA). Requires Shader Model 6.0 and the generated
// shaders/*.dxil in the data directory. The device must outlive its resources.
std::unique_ptr<gpu::Device> createDevice();
bool readRGBA8(const gpu::RenderTarget&, std::span<std::byte>);

} // namespace celestia::d3d12
