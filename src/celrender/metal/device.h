// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/device.h>

namespace celestia::metal
{

// Single-sample offscreen renderer. Loads shaders/celestia.metallib from the
// data directory. The device must outlive its resources.
std::unique_ptr<gpu::Device> createDevice();
bool readRGBA8(const gpu::RenderTarget&, std::span<std::byte>);

} // namespace celestia::metal
