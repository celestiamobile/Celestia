// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "context.h"
#include <celrender/device.h>

namespace celestia::webgpu
{

std::unique_ptr<gpu::Device> createDevice(const Context&);
wgpu::Texture colorTexture(const gpu::RenderTarget&);

struct Target;

// The device must outlive this wrapper. The frontend owns the native window.
class Surface final : private util::NoMove
{
public:
    Surface(gpu::Device&, wgpu::Surface);
    ~Surface();

    // Pass nullptr to detach before destroying the native window.
    void setSurface(wgpu::Surface);
    // The returned frame is borrowed until present() or setSurface().
    // Lost detaches the surface; supply a replacement before acquiring again.
    // Device loss returns Error; check Device::GetLostFuture() before retrying.
    // SuccessSuboptimal is usable until resize, replacement or Outdated.
    // Output samples (1 or 4) are independent of scene MSAA.
    [[nodiscard]] std::optional<gpu::FrameTarget> acquire(unsigned int width, unsigned int height,
                                                          wgpu::SurfaceGetCurrentTextureStatus& status, int samples = 1);
    // True means Dawn accepted Present, not that the frame was displayed.
    // Backend failures can be reported through the device instead.
    [[nodiscard]] bool present();

private:
    void unconfigure();

    gpu::Device& m_device;
    wgpu::Surface m_surface;
    std::unique_ptr<Target> m_target;
};

} // namespace celestia::webgpu
