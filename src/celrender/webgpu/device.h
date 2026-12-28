// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "context.h"
#include <celrender/device.h>

namespace celestia::webgpu
{

std::unique_ptr<gpu::Device> createDevice(const Context&);
wgpu::Texture colorTexture(const gpu::RenderTarget&);
// Unlike color, depth retains the sample count of the render target.
wgpu::Texture depthTexture(const gpu::RenderTarget&);

struct Target;

enum class FrameStatus
{
    Ready,
    Skip,
    SurfaceLost,
    DeviceLost,
    Error,
};

struct FrameResult
{
    FrameStatus status{ FrameStatus::Error };
    gpu::FrameTarget frame{};
};

// The device must outlive this wrapper. The frontend owns the native window.
class Surface final : private util::NoMove
{
public:
    Surface(gpu::Device&, wgpu::Surface);
    ~Surface();

    // Pass nullptr to detach before destroying the native window.
    void setSurface(wgpu::Surface);
    // Ready borrows the frame until present(), discard() or setSurface().
    // Skip retries next frame; SurfaceLost requires a replacement surface.
    // Output samples (1 or 4) are independent of scene MSAA.
    [[nodiscard]] FrameResult acquire(unsigned int width, unsigned int height, int samples = 1);
    void discard();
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
