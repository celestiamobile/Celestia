// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "webgpucontext.h"

#include <SDL_metal.h>
#include <imgui_impl_wgpu.h>

#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celestia/webgpu/renderer.h>
#include <celrender/webgpu/blit.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/surface.h>

namespace gpu = celestia::render::webgpu;

namespace celestia::sdl
{

struct WebGPUContext::Impl
{
    Impl(SDL_Window* window, CelestiaCore& core) : window(window), core(core) {}
    ~Impl()
    {
        renderer.reset();
        surface.reset();
        if (view != nullptr)
            SDL_Metal_DestroyView(view);
    }

    SDL_Window* window;
    CelestiaCore& core;
    SDL_MetalView view{ nullptr };
    std::unique_ptr<gpu::Context> context;
    std::unique_ptr<gpu::Surface> surface;
    std::unique_ptr<gpu::CoreRenderer> renderer;
    std::unique_ptr<gpu::RenderTarget> output;
    std::unique_ptr<gpu::TextureBlitter> blitter;
    unsigned int samples{ 1 };
};

WebGPUContext::WebGPUContext(SDL_Window* window, CelestiaCore& core) : m_impl(std::make_unique<Impl>(window, core)) {}
WebGPUContext::~WebGPUContext() = default;

bool WebGPUContext::initialize(engine::TextureResolution resolution, std::string& error)
{
    auto& impl = *m_impl;
    impl.context = gpu::Context::create({}, error);
    if (impl.context == nullptr)
        return false;
    impl.view = SDL_Metal_CreateView(impl.window);
    if (impl.view == nullptr)
    {
        error = std::string("Could not create the SDL Metal view: ") + SDL_GetError();
        return false;
    }
    wgpu::SurfaceSourceMetalLayer source;
    source.layer = SDL_Metal_GetLayer(impl.view);
    wgpu::SurfaceDescriptor descriptor;
    descriptor.nextInChain = &source;
    impl.surface = std::make_unique<gpu::Surface>(*impl.context);
    if (!impl.surface->initialize(descriptor, error))
        return false;
    impl.renderer = std::make_unique<gpu::CoreRenderer>(*impl.context, impl.core);
    if (!impl.renderer->initialize(resolution, error))
        return false;
    impl.samples = impl.core.getConfig()->renderDetails.output.presentAaSamples >= 4 ? 4u : 1u;
    impl.output = std::make_unique<gpu::RenderTarget>(*impl.context);
    impl.blitter = std::make_unique<gpu::TextureBlitter>(*impl.context);
    return impl.blitter->initialize(wgpu::TextureFormat::RGBA8UnormSrgb, error, impl.samples);
}

bool WebGPUContext::render(ImDrawData* drawData, std::string& error)
{
    auto& impl = *m_impl;
    WindowMetrics metrics;
    SDL_Metal_GetDrawableSize(impl.window, &metrics.width, &metrics.height);
    if (metrics.width <= 0 || metrics.height <= 0)
        return true;
    metrics.screenDpi = impl.core.getScreenDpi();
    metrics.textScaleFactor = impl.core.getTextScaleFactor();
    metrics.layoutDirection = impl.core.getLayoutDirection();
    auto [left, top, right, bottom] = impl.core.getSafeAreaInsets();
    metrics.insetLeft = left;
    metrics.insetTop = top;
    metrics.insetRight = right;
    metrics.insetBottom = bottom;
    if (!impl.surface->resize(metrics.width, metrics.height, error) ||
        !impl.renderer->render(metrics, error) ||
        !impl.output->resize(metrics.width, metrics.height, impl.samples, error, wgpu::TextureFormat::RGBA8UnormSrgb))
        return false;
    auto encoder = impl.context->device().CreateCommandEncoder();
    if (!impl.blitter->encode(encoder, impl.renderer->output().colorView(), *impl.output,
                              impl.renderer->outputMapping(), error))
        return false;
    auto pass = impl.output->beginPass(encoder, {}, false, false, false);
    ImGui_ImplWGPU_RenderDrawData(drawData, pass.Get());
    pass.End();
    auto commands = encoder.Finish();
    impl.context->queue().Submit(1, &commands);
    return impl.surface->present(impl.output->colorView(), error) != gpu::Surface::PresentResult::Error;
}

WGPUDevice WebGPUContext::device() const { return m_impl->context->device().Get(); }
unsigned int WebGPUContext::samples() const { return m_impl->samples; }

} // namespace celestia::sdl
