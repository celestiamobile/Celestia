// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/device.h>

namespace celestia::vulkan
{

// Offscreen renderer. The device must outlive its resources. Resolve MSAA color before readback.
std::unique_ptr<gpu::Device> createDevice();
bool readRGBA8(const gpu::RenderTarget&, std::span<std::byte>);

} // namespace celestia::vulkan
