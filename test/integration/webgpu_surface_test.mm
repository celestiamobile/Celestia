// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#import <QuartzCore/CAMetalLayer.h>

#include <string>

#include <doctest.h>

#include <celrender/webgpu/context.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/surface.h>

namespace gpu = celestia::render::webgpu;

TEST_CASE("WebGPU presents to a native Metal layer and resumes after suspension")
{
    @autoreleasepool
    {
        std::string error;
        auto context = gpu::Context::create({}, error);
        INFO(error);
        REQUIRE(context != nullptr);
        CAMetalLayer* layer = [CAMetalLayer layer];
        layer.frame = CGRectMake(0, 0, 65, 33);
        wgpu::SurfaceSourceMetalLayer metalSource;
        metalSource.layer = (__bridge void*)layer;
        wgpu::SurfaceDescriptor descriptor;
        descriptor.nextInChain = &metalSource;
        gpu::Surface surface(*context);
        REQUIRE(surface.initialize(descriptor, error));
        REQUIRE(surface.resize(65, 33, error));
        gpu::RenderTarget target(*context);
        REQUIRE(target.resize(65, 33, 1, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0.25, 0.5, 0.75, 1.0 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        CHECK(surface.present(target.colorView(), error) == gpu::Surface::PresentResult::Presented);
        CHECK(surface.format() == wgpu::TextureFormat::BGRA8UnormSrgb);
        for (int frame = 0; frame < 3; ++frame)
        {
            REQUIRE(surface.resize(65, 33, error));
            CHECK(surface.present(target.colorView(), error) == gpu::Surface::PresentResult::Presented);
        }
        REQUIRE(surface.resize(0, 0, error));
        CHECK(surface.present(target.colorView(), error) == gpu::Surface::PresentResult::Suspended);
        REQUIRE(surface.resize(33, 17, error));
        CHECK(surface.present(target.colorView(), error) == gpu::Surface::PresentResult::Presented);
        CHECK(context->healthy());
        CHECK(context->takeErrors().empty());
    }
}
