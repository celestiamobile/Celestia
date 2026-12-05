// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "qtwebgpu.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>

#include <celestia/celestiacore.h>
#include <celestia/webgpu/renderer.h>
#include <celimage/pixelformat.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/surface.h>

namespace gpu = celestia::render::webgpu;

namespace celestia::qt
{

struct WebGpuWidgetRenderer::Impl
{
    explicit Impl(CelestiaCore& core) : core(core) {}
    CelestiaCore& core;
    std::unique_ptr<gpu::Context> context;
    std::unique_ptr<gpu::Surface> surface;
    std::unique_ptr<gpu::CoreRenderer> renderer;
    CAMetalLayer* layer{ nil };
};

WebGpuWidgetRenderer::WebGpuWidgetRenderer(CelestiaCore& core) : m_impl(std::make_unique<Impl>(core)) {}
WebGpuWidgetRenderer::~WebGpuWidgetRenderer() = default;

bool WebGpuWidgetRenderer::initialize(WId nativeView, engine::TextureResolution resolution, std::string& error,
                                      std::optional<bool> linearRendering)
{
    auto& impl = *m_impl;
    impl.context = gpu::Context::create({}, error);
    if (impl.context == nullptr)
        return false;
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(nativeView);
    view.wantsLayer = YES;
    impl.layer = [CAMetalLayer layer];
    view.layer = impl.layer;
    wgpu::SurfaceSourceMetalLayer source;
    source.layer = (__bridge void*)impl.layer;
    wgpu::SurfaceDescriptor descriptor;
    descriptor.nextInChain = &source;
    impl.surface = std::make_unique<gpu::Surface>(*impl.context);
    if (!impl.surface->initialize(descriptor, error))
        return false;
    impl.renderer = std::make_unique<gpu::CoreRenderer>(*impl.context, impl.core);
    return impl.renderer->initialize(resolution, error, linearRendering);
}

bool WebGpuWidgetRenderer::render(const WindowMetrics& metrics, double scale, std::string& error)
{
    auto& impl = *m_impl;
    impl.layer.contentsScale = scale;
    if (!impl.surface->resize(metrics.width, metrics.height, error) ||
        !impl.renderer->render(metrics, error))
        return false;
    return impl.surface->present(impl.renderer->output().colorView(), impl.renderer->outputMapping(), error) !=
        gpu::Surface::PresentResult::Error;
}

QImage WebGpuWidgetRenderer::grabFramebuffer(std::string& error)
{
    auto& impl = *m_impl;
    if (impl.renderer == nullptr || impl.renderer->output().width() == 0)
    {
        error = "Cannot capture a WebGPU frame before the first draw.";
        return {};
    }
    const auto& output = impl.renderer->output();
    QImage image(output.width(), output.height(), QImage::Format_RGBA8888);
    std::array<int, 4> viewport{ 0, 0, image.width(), image.height() };
    if (!impl.core.captureImage(reinterpret_cast<std::byte*>(image.bits()), viewport, engine::PixelFormat::RGBA))
    {
        error = "Could not read the WebGPU frame.";
        return {};
    }
    return image;
}

void WebGpuWidgetRenderer::getInfo(std::map<std::string, std::string>& info) const
{
    const auto& context = *m_impl->context;
    info["API"] = "WebGPU";
    info["APIVersion"] = "Dawn / Metal";
    info["Renderer"] = context.adapterName();
    info["MaxTextureSize"] = std::to_string(context.limits().maxTextureDimension2D);
    info["MaxTextureUnits"] = std::to_string(context.limits().maxSampledTexturesPerShaderStage);
}

} // namespace celestia::qt
