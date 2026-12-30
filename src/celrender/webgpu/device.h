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
class Surface final : private util::NoMove, private gpu::FrameSource
{
public:
    Surface(gpu::Device&, wgpu::Surface);
    ~Surface();

    // Pass nullptr to detach before destroying the native window.
    void setSurface(wgpu::Surface);
    // For Core draws, prepare reserves the target without fetching the drawable.
    // Check frameStatus() after draw. Only Ready has a drawable to present;
    // failed acquisition invalidates the borrowed frame.
    [[nodiscard]] FrameResult prepare(unsigned int width, unsigned int height, int samples = 1);
    [[nodiscard]] FrameStatus frameStatus() const { return m_status; }
    // For direct texture access, acquire fetches the drawable immediately.
    // Both methods borrow the frame until present(), discard() or setSurface().
    // Skip retries next frame; SurfaceLost requires a replacement surface.
    // Output samples (1 or 4) are independent of scene MSAA.
    [[nodiscard]] FrameResult acquire(unsigned int width, unsigned int height, int samples = 1);
    void discard() override;
    // True means Dawn accepted Present, not that the frame was displayed.
    // Backend failures can be reported through the device instead.
    [[nodiscard]] bool present();

private:
    bool acquireDrawable() override;
    FrameStatus fetchDrawable();
    void unconfigure();

    gpu::Device& m_device;
    wgpu::Surface m_surface;
    std::unique_ptr<Target> m_target;
    FrameStatus m_status{ FrameStatus::Skip };
    bool m_pending{ false };
};

} // namespace celestia::webgpu
