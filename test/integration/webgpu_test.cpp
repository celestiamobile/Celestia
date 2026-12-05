// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <cstddef>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <celrender/webgpu/context.h>
#include <celrender/webgpu/buffer.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/starfield.h>
#include <celrender/webgpu/blit.h>
#include <celrender/webgpu/texture.h>
#include <celrender/webgpu/mesh.h>
#include <celrender/webgpu/atmosphere.h>
#include <celrender/webgpu/lines.h>
#include <celrender/webgpu/sprites.h>

namespace gpu = celestia::render::webgpu;

TEST_CASE("WebGPU creates a hardware device")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    std::cout << "WebGPU adapter: " << context->adapterName() << '\n';
#ifdef __APPLE__
    CHECK(context->backend() == wgpu::BackendType::Metal);
#endif
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU antialiased line batches preserve width near clipping and foreground depth")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 4> foreground{
        gpu::MeshVertex{ { 0.2f, -1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 1, -1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 1, 1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 0.2f, 1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
    };
    const std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
    auto mesh = gpu::Mesh::create(*context, foreground, indices, error);
    REQUIRE(mesh != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    const std::array<gpu::LineSegment, 6> lines{
        gpu::LineSegment{ { -0.9f, 0, 0 }, { 0.9f, 0, 0 }, { 1, 0, 0, 0.5f } },
        gpu::LineSegment{ { -0.5f, -0.8f, -2 }, { -0.5f, 0.8f, 0 }, { 0, 1, 0, 1 } },
        gpu::LineSegment{ { -0.9f, -0.6f, -2 }, { -0.1f, -0.6f, -2 }, { 1, 1, 0, 1 } },
        gpu::LineSegment{ { 0, -0.5f, 0 }, { 0, -0.5f, 0 }, { 1, 0, 1, 1 } },
        gpu::LineSegment{ { -0.9f, -0.75f, 0 }, { 0.1f, -0.75f, 0 }, { 1, 0, 0, 0.8f }, { 0, 1 } },
        gpu::LineSegment{ { -0.9f, 0.6f, -2 }, { 0.1f, 0.6f, 0.2f }, { 0, 0, 1, 1 }, { 0, 1 } },
    };
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        gpu::LitMeshPipeline opaque(*context);
        gpu::LitMeshPipeline::Options opaqueOptions;
        opaqueOptions.samples = samples;
        REQUIRE(opaque.initialize(opaqueOptions, error));
        gpu::LinePipeline pipeline(*context);
        gpu::LinePipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        for (float width : { 2.0f, 6.0f })
        {
            CAPTURE(width);
            gpu::LinePipeline::Parameters parameters;
            parameters.viewport = { 65, 65 };
            parameters.width = width;
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            gpu::LitMeshPipeline::Parameters meshParameters;
            meshParameters.diffuseColor = { 0, 0, 1, 1 };
            REQUIRE(opaque.draw(pass, *mesh, *white, meshParameters, error));
            REQUIRE(pipeline.draw(pass, lines, parameters, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            CHECK(std::abs(std::to_integer<int>(pixels[center]) - 128) <= 1);
            unsigned int rows = 0;
            for (unsigned int y = 25; y < 40; ++y)
                rows += std::to_integer<int>(pixels[(y * 65 + 32) * 4]) > 100;
            CHECK(rows >= (width == 2 ? 1u : 5u));
            CHECK(rows <= (width == 2 ? 3u : 7u));
            CHECK(pixels[(32 * 65 + 48) * 4] == std::byte{ 0 });
            CHECK(pixels[(32 * 65 + 48) * 4 + 2] == std::byte{ 255 });
            CHECK(std::to_integer<int>(pixels[(12 * 65 + 16) * 4 + 1]) > 200);
            CHECK(pixels[(50 * 65 + 16) * 4 + 1] == std::byte{ 0 });
            CHECK(pixels[(52 * 65 + 24) * 4] == std::byte{ 0 });
            CHECK(pixels[(48 * 65 + 32) * 4] == std::byte{ 0 });
            CHECK(std::to_integer<int>(pixels[(56 * 65 + 7) * 4]) < 40);
            CHECK(std::to_integer<int>(pixels[(56 * 65 + 31) * 4]) > 160);
            CHECK(std::to_integer<int>(pixels[(13 * 65 + 20) * 4 + 2]) > 125);
            CHECK(std::to_integer<int>(pixels[(13 * 65 + 32) * 4 + 2]) > 215);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU world sprites preserve alpha depth detail prefixes and angular fading")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::SpriteInstance, 3> instances{
        gpu::SpriteInstance{ { -0.5f, 0, 0 }, 0.2f, { 1, 0, 0, 0.5f } },
        gpu::SpriteInstance{ { 0.5f, 0, 0 }, 0.2f, { 0, 0, 1, 0.5f } },
        gpu::SpriteInstance{ { 0, 0, 0.5f }, 0.2f, { 0, 1, 0, 1 } },
    };
    auto batch = gpu::SpriteBatch::create(*context, instances, error);
    REQUIRE(batch != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 128 };
    gpu::Texture2D::Options textureOptions;
    textureOptions.sRGB = false;
    auto texture = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), textureOptions, error);
    REQUIRE(texture != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0.25f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0.25f }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0.25f }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        gpu::SpritePipeline sprites(*context);
        gpu::SpritePipeline::Options options;
        options.samples = samples;
        options.depthTest = true;
        REQUIRE(sprites.initialize(options, error));
        gpu::LitMeshPipeline opaque(*context);
        gpu::LitMeshPipeline::Options meshOptions;
        meshOptions.samples = samples;
        REQUIRE(opaque.initialize(meshOptions, error));
        unsigned int normalWidth = 0;
        for (auto scenario : { 0, 1, 2, 3, 4, 5 })
        {
            CAPTURE(scenario);
            gpu::SpritePipeline::Parameters parameters;
            auto count = scenario == 0 ? 3u : 1u;
            if (scenario == 2)
                parameters.sprite[0] = 2;
            else if (scenario == 3 || scenario == 4)
            {
                parameters.sprite[2] = 0.1f;
                parameters.sprite[3] = scenario == 3 ? 10 : 1;
            }
            else if (scenario == 5)
                parameters.viewFromModel[14] = -2;
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            gpu::LitMeshPipeline::Parameters black;
            black.diffuseColor = { 0, 0, 0, 1 };
            REQUIRE(opaque.draw(pass, *mesh, *texture, black, error));
            REQUIRE(sprites.draw(pass, *batch, count, *texture, parameters, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto red = (32 * 65 + 16) * 4;
            auto blue = (32 * 65 + 48) * 4 + 2;
            CHECK(std::abs(std::to_integer<int>(pixels[red]) -
                           (scenario >= 4 ? 0 : scenario == 3 ? 5 : 64)) <= 1);
            CHECK(std::abs(std::to_integer<int>(pixels[blue]) - (scenario == 0 ? 64 : 0)) <= 1);
            CHECK(pixels[(32 * 65 + 32) * 4 + 1] == std::byte{ 0 });
            unsigned int width = 0;
            for (unsigned int x = 0; x < 65; ++x)
                width += std::to_integer<int>(pixels[(32 * 65 + x) * 4]) > 10;
            if (scenario == 1)
                normalWidth = width;
            else if (scenario == 2)
                CHECK(std::abs(static_cast<int>(width) - 2 * static_cast<int>(normalWidth)) <= 2);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU globular sprites fade dense cores and morph sizes without losing subpixel stars")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::SpriteInstance instance{ { 0, 0, 0 }, 0.1f, { 1, 0, 0, 1 }, 0.5f };
    auto batch = gpu::SpriteBatch::create(*context, std::span(&instance, 1), error);
    REQUIRE(batch != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    gpu::Texture2D::Options textureOptions;
    textureOptions.sRGB = false;
    auto texture = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), textureOptions, error);
    REQUIRE(texture != nullptr);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        gpu::SpritePipeline sprites(*context);
        gpu::SpritePipeline::Options options;
        options.samples = samples;
        REQUIRE(sprites.initialize(options, error));
        unsigned int normalWidth = 0;
        for (auto scenario : { 0, 1, 2, 3, 4 })
        {
            CAPTURE(scenario);
            gpu::SpritePipeline::Parameters parameters;
            parameters.viewFromModel[14] = -0.5f;
            parameters.sprite = { 1, scenario == 2 ? 4.0f : 1.0f, 4.0f / 65, 0 };
            parameters.cluster = { scenario == 1 ? 0.0f : 1.0f,
                                   scenario == 4 ? 100.0f : 0.1f, 0.5f, scenario == 3 ? 2.0f : 1.0f };
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            REQUIRE(sprites.draw(pass, *batch, 1, *texture, parameters, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            CHECK(std::abs(std::to_integer<int>(pixels[(32 * 65 + 32) * 4]) -
                           (scenario == 1 || scenario == 2 ? 255 : 128)) <= 1);
            unsigned int width = 0;
            for (unsigned int x = 0; x < 65; ++x)
                width += std::to_integer<int>(pixels[(32 * 65 + x) * 4]) > 10;
            if (scenario == 0)
                normalWidth = width;
            else if (scenario == 3)
                CHECK(std::abs(static_cast<int>(width) - 2 * static_cast<int>(normalWidth)) <= 2);
            else if (scenario == 4)
                CHECK(width == 1);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU atmosphere transmission respects partitioned foreground depth")
{
    std::string error;
    gpu::Context::Options contextOptions;
    SUBCASE("portable two-pass composition") { contextOptions.enableDualSourceBlending = false; }
    SUBCASE("optional single-pass composition") { contextOptions.enableDualSourceBlending = true; }
    auto context = gpu::Context::create(contextOptions, error);
    INFO(error);
    REQUIRE(context != nullptr);
    CHECK(context->device().HasFeature(wgpu::FeatureName::DualSourceBlending) ==
          (contextOptions.enableDualSourceBlending &&
           context->adapter().HasFeature(wgpu::FeatureName::DualSourceBlending)));
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0.25f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0.25f }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0.25f }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    gpu::RenderTarget target(*context);
    gpu::AtmospherePipeline atmosphere(*context);
    gpu::ScatteringParameters scattering;
    scattering.atmosphereFromView[14] = 3;
    scattering.radiusScaleHeights = { 1.5f, 1, 10, 10 };
    scattering.absorptionPhase = { 1, 2, 3, 0 };
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(33, 33, samples, error));
        gpu::LitMeshPipeline pipeline(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        for (auto foreground : { 0, 1, 2 })
        {
            CAPTURE(foreground);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 1, 1, 1, 1 });
            pass.SetViewport(0, 0, 33, 33, 0.5f, 1);
            REQUIRE(pipeline.draw(pass, *mesh, *white, {}, error));
            pass.End();
            float scale = foreground == 1 ? 0.25f : foreground == 2 ? 1.1f : 1.0f;
            const std::array<gpu::AtmospherePipeline::DepthInterval, 2> intervals{
                gpu::AtmospherePipeline::DepthInterval{ 100, 1000, 0, 0.5f },
                gpu::AtmospherePipeline::DepthInterval{ scale, 5 * scale, 0.5f, 1 },
            };
            REQUIRE(atmosphere.encode(encoder, target, scattering, std::numbers::pi_v<float> / 4,
                                       intervals, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (16 * 33 + 16) * 4;
            for (unsigned int channel = 0; channel < 3; ++channel)
            {
                float column = 0.1f * (1.0f - std::exp(-5.0f));
                float expected = foreground == 1 ? 255 : 255 * std::exp(-(channel + 1.0f) * column);
                CHECK(std::abs(std::to_integer<int>(pixels[center + channel]) - expected) <= 1.5f);
            }
            CHECK(pixels[center + 3] == std::byte{ 255 });
        }
        for (auto shadowed : { 0, 1, 2, 3, 4, 5, 6, 7 })
        {
            CAPTURE(shadowed);
            auto shadowScattering = scattering;
            shadowScattering.mieRayleigh = { 2, 0, 0, 0 };
            shadowScattering.absorptionPhase = {};
            if (shadowed >= 5)
            {
                shadowScattering.radiusScaleHeights[3] = 20;
                shadowScattering.mieRayleigh = { 2, 0.1f, 0.1f, 0.1f };
            }
            if (shadowed == 1)
            {
                auto& shadow = shadowScattering.eclipses.shadows[0];
                shadow.texGenS[3] = shadow.texGenT[3] = 0.5f;
                shadow.falloffDepth = { -1, 1, 0, 0 };
            }
            else if (shadowed == 2)
            {
                shadowScattering.rings.ringFromSpace[13] = -1;
                shadowScattering.rings.geometry = { 0.5f, 3, 1, 0 };
                shadowScattering.rings.light = { 0, 1, 0, 0 };
            }
            else if (shadowed >= 3)
            {
                shadowScattering.lightColor = { 0.4f, 0, 0, 0 };
                shadowScattering.integration[1] = 1;
                auto& source = shadowScattering.additionalLights[0];
                source.color = { 0, 0.8f, 0, 0 };
                if (shadowed == 7)
                {
                    shadowScattering.integration[1] = 7;
                    source.color[1] /= 7;
                    std::fill(shadowScattering.additionalLights.begin() + 1,
                              shadowScattering.additionalLights.end(), source);
                }
                if (shadowed == 4 || shadowed == 6)
                {
                    auto& shadow = source.eclipses.shadows[0];
                    shadow.texGenS[3] = shadow.texGenT[3] = 0.5f;
                    shadow.falloffDepth = { -1, 1, 0, 0 };
                }
            }
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.diffuseColor = { 0, 0, 0, 1 };
            REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
            pass.End();
            const std::array<gpu::AtmospherePipeline::DepthInterval, 1> intervals{
                gpu::AtmospherePipeline::DepthInterval{ 1, 5, 0, 1 },
            };
            REQUIRE(atmosphere.encode(encoder, target, shadowScattering, std::numbers::pi_v<float> / 4,
                                       intervals, error, shadowed == 2 ? white.get() : nullptr));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (16 * 33 + 16) * 4;
            if (shadowed == 1 || shadowed == 2)
                CHECK(pixels[center] == std::byte{ 0 });
            else
                CHECK(std::to_integer<int>(pixels[center]) > 4);
            if (shadowed >= 3)
            {
                int green = std::to_integer<int>(pixels[center + 1]);
                int red = std::to_integer<int>(pixels[center]);
                CHECK(std::abs(green - (shadowed == 4 || shadowed == 6 ? 0 : 2 * red)) <= 2);
                CHECK(pixels[center + 2] == std::byte{ 0 });
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU adaptive atmosphere shading preserves silhouettes and foreground edges")
{
    std::string error;
    gpu::Context::Options contextOptions;
    SUBCASE("portable composition") { contextOptions.enableDualSourceBlending = false; }
    SUBCASE("dual-source composition") { contextOptions.enableDualSourceBlending = true; }
    auto context = gpu::Context::create(contextOptions, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 3> background{
        gpu::MeshVertex{ { -1, -1, 0.25f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0.75f }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0.25f }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<gpu::MeshVertex, 3> foreground{
        gpu::MeshVertex{ { -0.8f, -0.7f, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 0.65f, -0.4f, -0.5f }, { 0, 0, 1 }, { 1, 0 } },
        gpu::MeshVertex{ { 0.55f, 0.8f, -0.5f }, { 0, 0, 1 }, { 1, 1 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto plane = gpu::Mesh::create(*context, background, indices, error);
    auto triangle = gpu::Mesh::create(*context, foreground, indices, error);
    REQUIRE(plane != nullptr);
    REQUIRE(triangle != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(97, 65, 4, error));
    gpu::LitMeshPipeline pipeline(*context);
    gpu::LitMeshPipeline::Options options;
    options.samples = 4;
    REQUIRE(pipeline.initialize(options, error));
    gpu::ScatteringParameters scattering;
    scattering.atmosphereFromView[14] = 3;
    scattering.radiusScaleHeights = { 1.5f, 1, 10, 10 };
    scattering.absorptionPhase = { 1, 2, 3, 0 };
    const std::array<gpu::AtmospherePipeline::DepthInterval, 1> intervals{
        gpu::AtmospherePipeline::DepthInterval{ 1, 5, 0, 1 },
    };
    for (bool illuminated : { false, true })
    for (bool foregroundGeometry : { false, true })
    {
        CAPTURE(illuminated);
        CAPTURE(foregroundGeometry);
        if (illuminated)
            scattering.mieRayleigh = { 0.5f, 0.1f, 0.2f, 0.3f };
        std::vector<std::byte> reference;
        for (int mode : { 0, 1, 2 })
        {
            if (mode == 2 && foregroundGeometry)
                continue;
            auto sampling = mode == 0 ? gpu::AtmospherePipeline::Sampling::PerSample
                                      : gpu::AtmospherePipeline::Sampling::Adaptive;
            gpu::AtmospherePipeline atmosphere(*context, sampling);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 1, 1, 1, 1 });
            if (foregroundGeometry)
            {
                REQUIRE(pipeline.draw(pass, *plane, *white, {}, error));
                REQUIRE(pipeline.draw(pass, *triangle, *white, {}, error));
            }
            pass.End();
            REQUIRE(atmosphere.encode(encoder, target, scattering, std::numbers::pi_v<float> / 4,
                                       intervals, error, nullptr, nullptr, mode != 2));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            if (reference.empty())
                reference = std::move(pixels);
            else
            {
                int largestDifference = 0;
                std::uint64_t totalDifference = 0;
                for (std::size_t i = 0; i < pixels.size(); ++i)
                {
                    int difference = std::abs(std::to_integer<int>(pixels[i]) -
                                              std::to_integer<int>(reference[i]));
                    largestDifference = std::max(largestDifference, difference);
                    totalDifference += difference;
                }
                CHECK(largestDifference <= 3);
                CHECK(totalDifference < pixels.size() / 5);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU translucent meshes blend in draw order without depth writes")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 1, -1, 0 }, { 0, 0, 1 }, { 1, 0 } },
        gpu::MeshVertex{ { 0, 1, 0 }, { 0, 0, 1 }, { 0.5f, 1 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(9, 9, 1, error));
    gpu::LitMeshPipeline pipeline(*context);
    gpu::LitMeshPipeline::Options options;
    options.alphaBlend = true;
    options.depthWrite = false;
    REQUIRE(pipeline.initialize(options, error));
    auto encoder = context->device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, { 0, 1, 0, 1 });
    gpu::LitMeshPipeline::Parameters parameters;
    parameters.clipFromModel[14] = -0.5f;
    parameters.diffuseColor = { 1, 0, 0, 0.5f };
    REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
    parameters.clipFromModel[14] = 0.5f;
    parameters.diffuseColor = { 0, 0, 1, 0.5f };
    REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
    pass.End();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    auto center = (4 * 9 + 4) * 4;
    CHECK(std::abs(std::to_integer<int>(pixels[center]) - 64) <= 1);
    CHECK(std::abs(std::to_integer<int>(pixels[center + 1]) - 64) <= 1);
    CHECK(std::abs(std::to_integer<int>(pixels[center + 2]) - 128) <= 1);
    CHECK(pixels[center + 3] == std::byte{ 255 });
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU presentation warps retain aspect adjusted UV orientation intensity and MSAA")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    std::vector<std::byte> texels(128 * 64 * 4);
    for (unsigned int y = 0; y < 64; ++y)
        for (unsigned int x = 0; x < 128; ++x)
        {
            auto offset = (y * 128 + x) * 4;
            texels[offset] = static_cast<std::byte>(2 * x);
            texels[offset + 1] = static_cast<std::byte>(4 * y);
            texels[offset + 3] = std::byte{ 17 };
        }
    gpu::Texture2D::Options options;
    options.sRGB = options.mipmaps = false;
    auto texture = gpu::Texture2D::create(*context, 128, 64, texels, options, error);
    REQUIRE(texture != nullptr);
    constexpr std::array<gpu::TextureBlitter::WarpVertex, 4> vertices{{
        { { -1, -1 }, { 0, 0 }, 0.75f },
        { { 1, -1 }, { 1, 0 }, 0.75f },
        { { -1, 1 }, { 0, 1 }, 0.25f },
        { { 1, 1 }, { 1, 1 }, 0.25f },
    }};
    constexpr std::array<std::uint32_t, 6> indices{ 2, 0, 1, 2, 1, 3 };
    gpu::TextureBlitter blitter(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(128, 64, samples, error));
        REQUIRE(blitter.initializeWarped(target.format(), vertices, indices, error, samples));
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, texture->view(), target, {}, error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto at = [&](unsigned int x, unsigned int y, unsigned int channel)
        {
            return std::to_integer<int>(pixels[(y * 128 + x) * 4 + channel]);
        };
        for (auto y : { 8u, 32u, 56u })
            for (auto x : { 40u, 64u, 88u })
            {
                float intensity = 0.25f + 0.5f * (y + 0.5f) / 64;
                CHECK(std::abs(at(x, y, 0) - 2 * x * intensity) < 1.5f);
                CHECK(std::abs(at(x, y, 1) - 4 * y * intensity) < 1.5f);
                CHECK(at(x, y, 3) == 255);
            }
        CHECK(at(8, 32, 0) == 0);
        CHECK(at(120, 32, 1) == 0);
        CHECK(at(8, 32, 3) == 255);
    }
    auto invalid = indices;
    invalid.back() = vertices.size();
    CHECK_FALSE(blitter.initializeWarped(target.format(), vertices, invalid, error));
    CHECK_FALSE(error.empty());
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU HDR targets retain highlights until display mapping")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget hdr(*context);
    gpu::RenderTarget display(*context);
    REQUIRE(display.resize(3, 1, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(display.format(), error));
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(hdr.resize(3, 1, samples, error, wgpu::TextureFormat::RGBA16Float));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = hdr.beginPass(encoder, { 4, 1, 0.25, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> raw;
        REQUIRE(hdr.readPixels(raw, error));
        CHECK(raw.size() == 24);
        for (auto curve : { gpu::DisplayMapping::Curve::None, gpu::DisplayMapping::Curve::Exponential,
                            gpu::DisplayMapping::Curve::ACES, gpu::DisplayMapping::Curve::Reinhard })
        {
            CAPTURE(curve);
            gpu::DisplayMapping mapping{ curve, 0.5f };
            encoder = context->device().CreateCommandEncoder();
            REQUIRE(blitter.encode(encoder, hdr.colorView(), display.colorView(), mapping, error));
            commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                float x = std::array{ 4.0f, 1.0f, 0.25f }[channel];
                float expected = x;
                if (curve != gpu::DisplayMapping::Curve::None)
                {
                    x *= mapping.exposure;
                    switch (curve)
                    {
                    case gpu::DisplayMapping::Curve::Exponential: expected = 1 - std::exp(-x); break;
                    case gpu::DisplayMapping::Curve::ACES:
                        expected = (x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f);
                        break;
                    case gpu::DisplayMapping::Curve::Reinhard: expected = x / (1 + x); break;
                    default: break;
                    }
                }
                CHECK(std::abs(std::to_integer<int>(pixels[channel]) -
                               std::round(std::clamp(expected, 0.0f, 1.0f) * 255)) <= 1);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU blit bindings preserve deferred sources and display mappings")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Texture2D::Options options;
    options.sRGB = options.mipmaps = false;
    const std::array<unsigned char, 4> red{ 128, 0, 0, 255 };
    const std::array<unsigned char, 4> green{ 0, 192, 0, 255 };
    auto first = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(red)), options, error);
    auto second = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(green)), options, error);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    using Curve = gpu::DisplayMapping::Curve;
    const std::array<gpu::DisplayMapping, 8> mappings{
        gpu::DisplayMapping{},
        gpu::DisplayMapping{},
        gpu::DisplayMapping{ Curve::Reinhard, 0.5f },
        gpu::DisplayMapping{ Curve::Reinhard, 2.0f },
        gpu::DisplayMapping{ Curve::None, 1, true },
        gpu::DisplayMapping{ Curve::None, 1, true },
        gpu::DisplayMapping{ Curve::None, 1, true },
        gpu::DisplayMapping{ Curve::None, 1, true },
    };
    std::array<std::unique_ptr<gpu::RenderTarget>, mappings.size()> targets;
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(wgpu::TextureFormat::RGBA8Unorm, error));
    auto encoder = context->device().CreateCommandEncoder();
    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        CAPTURE(i);
        targets[i] = std::make_unique<gpu::RenderTarget>(*context);
        REQUIRE(targets[i]->resize(1, 1, 1, error));
        if (i == targets.size() - 1)
            REQUIRE(blitter.initialize(targets[i]->format(), error));
        const auto& source = i == 5 ? *second : *first;
        REQUIRE(blitter.encode(encoder, source.view(), *targets[i], mappings[i], error));
    }
    // Drop the cache and source owners before the deferred commands execute.
    REQUIRE(blitter.initialize(wgpu::TextureFormat::RGBA8Unorm, error));
    first.reset();
    second.reset();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        CAPTURE(i);
        std::vector<std::byte> pixels;
        REQUIRE(targets[i]->readPixels(pixels, error));
        const auto& texel = i == 5 ? green : red;
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            float value = texel[channel] / 255.0f;
            if (mappings[i].decodeSRGB)
                value = value <= 0.04045f ? value / 12.92f :
                    std::pow((value + 0.055f) / 1.055f, 2.4f);
            if (mappings[i].curve == Curve::Reinhard)
            {
                value *= mappings[i].exposure;
                value /= 1 + value;
            }
            CHECK(std::abs(std::to_integer<int>(pixels[channel]) - std::round(value * 255)) <= 1);
        }
        CHECK(pixels[3] == std::byte{ 255 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU uploads compressed texture mip tails without GL capabilities")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    REQUIRE(context->device().HasFeature(wgpu::FeatureName::TextureCompressionBC));
    const std::array<unsigned char, 8> red{ 0, 248, 0, 0, 0, 0, 0, 0 };
    const std::array<unsigned char, 8> green{ 224, 7, 0, 0, 0, 0, 0, 0 };
    const std::array<unsigned char, 8> blue{ 31, 0, 0, 0, 0, 0, 0, 0 };
    const std::array<std::span<const std::byte>, 3> levels{
        std::as_bytes(std::span(red)), std::as_bytes(std::span(green)), std::as_bytes(std::span(blue)),
    };
    gpu::Texture2D::Options options;
    options.sRGB = false;
    auto texture = gpu::Texture2D::createCompressed(*context, 4, 4, wgpu::TextureFormat::BC1RGBAUnorm,
                                                   levels, options, error);
    REQUIRE(texture != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(1, 1, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(target.format(), error));
    for (unsigned int level = 0; level < 3; ++level)
    {
        CAPTURE(level);
        wgpu::TextureViewDescriptor view;
        view.baseMipLevel = level;
        view.mipLevelCount = 1;
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, texture->texture().CreateView(&view), target.colorView(), error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        for (unsigned int channel = 0; channel < 3; ++channel)
            CHECK(std::to_integer<int>(pixels[channel]) == (channel == level ? 255 : 0));
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU material maps affect normals specular emission and overlays")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0 }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0 }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    auto texture = [&](std::array<unsigned char, 4> rgba)
    {
        gpu::Texture2D::Options options;
        options.sRGB = false;
        return gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(rgba)), options, error);
    };
    auto white = texture({ 255, 255, 255, 255 });
    auto normal = texture({ 255, 128, 128, 255 });
    auto mask = texture({ 128, 128, 128, 255 });
    auto emission = texture({ 0, 128, 0, 255 });
    auto overlay = texture({ 255, 0, 0, 128 });
    auto blue = texture({ 0, 0, 255, 255 });
    REQUIRE(white != nullptr);
    REQUIRE(normal != nullptr);
    REQUIRE(mask != nullptr);
    REQUIRE(emission != nullptr);
    REQUIRE(overlay != nullptr);
    REQUIRE(blue != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(9, 9, 1, error));
    gpu::LitMeshPipeline pipeline(*context);
    REQUIRE(pipeline.initialize({}, error));
    for (unsigned int scenario = 0; scenario < 8; ++scenario)
    {
        CAPTURE(scenario);
        gpu::LitMeshPipeline::Parameters parameters;
        parameters.viewFromModel[14] = -2;
        gpu::LitMeshPipeline::Maps maps;
        std::array<int, 3> expected{};
        const auto* base = white.get();
        if (scenario == 0)
        {
            maps.normal = normal.get();
            parameters.lightDirection = { 1, 0, 0 };
            expected = { 255, 255, 255 };
        }
        else if (scenario == 1)
        {
            maps.specular = mask.get();
            parameters.diffuseColor = { 0, 0, 0, 1 };
            parameters.specularColor = { 0, 0, 1 };
            parameters.specularPower = 32;
            expected = { 0, 0, 128 };
        }
        else if (scenario == 2 || scenario == 3)
        {
            maps.emissive = emission.get();
            parameters.diffuseColor = { 0, 0, 0, 1 };
            parameters.emissiveColor = { 1, 1, 1 };
            parameters.nightMap = true;
            if (scenario == 3)
            {
                parameters.lightDirection = { 0, 0, -1 };
                expected = { 0, 128, 0 };
            }
        }
        else if (scenario == 4)
        {
            maps.overlay = overlay.get();
            base = blue.get();
            expected = { 128, 0, 127 };
        }
        else
        {
            maps.ringShadow = overlay.get();
            parameters.ringShadow.ringFromSpace[13] = -1;
            parameters.ringShadow.geometry = { 0.5f, 1.5f, 1, 0 };
            parameters.ringShadow.light = { 0, 1, 1, 0 };
            expected = { 127, 127, 127 };
            if (scenario == 6)
            {
                parameters.ringShadow.geometry = { 2, 3, 1, 0 };
                expected = { 255, 255, 255 };
            }
            else if (scenario == 7)
            {
                parameters.ringShadow.light = { 0, -1, -1, 0 };
                expected = { 255, 255, 255 };
            }
        }
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(pipeline.draw(pass, *mesh, *base, parameters, error, std::nullopt, &maps));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto center = (4 * 9 + 4) * 4;
        for (std::size_t channel = 0; channel < 3; ++channel)
            CHECK(std::abs(std::to_integer<int>(pixels[center + channel]) - expected[channel]) <= 1);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU ring shadows filter surface and atmospheric lighting without final-mip bleeding")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    std::array<std::vector<std::byte>, 4> pixels;
    std::array<std::span<const std::byte>, 4> mips;
    const std::array<unsigned int, 4> opacity{ 0, 128, 192, 255 };
    for (unsigned int level = 0; level < mips.size(); ++level)
    {
        pixels[level].resize((8u >> level) * 4, std::byte{ 255 });
        for (std::size_t offset = 3; offset < pixels[level].size(); offset += 4)
            pixels[level][offset] = static_cast<std::byte>(opacity[level]);
        mips[level] = pixels[level];
    }
    gpu::Texture2D::Options textureOptions;
    textureOptions.sRGB = false;
    auto rings = gpu::Texture2D::createMipmapped(*context, 8, 1, mips, textureOptions, error);
    REQUIRE(rings != nullptr);
    const std::array<std::byte, 4> texel{ std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } };
    auto white = gpu::Texture2D::create(*context, 1, 1, texel, textureOptions, error);
    REQUIRE(white != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0 }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0 }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget target(*context);
    gpu::AtmospherePipeline atmosphere(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(9, 9, samples, error));
        gpu::LitMeshPipeline pipeline(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        int previousAtmosphere = 256;
        for (unsigned int scenario = 0; scenario < 3; ++scenario)
        {
            CAPTURE(scenario);
            float footprint = scenario == 0 ? 0 : scenario == 1 ? 0.25f : 1;
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.viewFromModel[14] = -2;
            parameters.lightColor = { 1, 0, 0 };
            parameters.ringShadow.ringFromSpace[13] = -1;
            parameters.ringShadow.geometry = { 0.5f, 3, 1, footprint };
            parameters.ringShadow.light = { 0, 1, 1, 0 };
            parameters.additionalLightCount = 1;
            auto& extra = parameters.additionalLights[0];
            extra.color = { 0, 0, 1, 0 };
            extra.rings = parameters.ringShadow;
            extra.rings.geometry[3] = 0;
            gpu::LitMeshPipeline::Maps maps;
            maps.ringShadow = rings.get();
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error, std::nullopt, &maps));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> rendered;
            REQUIRE(target.readPixels(rendered, error));
            constexpr auto center = (4 * 9 + 4) * 4;
            CHECK(std::abs(std::to_integer<int>(rendered[center]) - (255 - static_cast<int>(opacity[scenario]))) <= 1);
            CHECK(rendered[center + 2] == std::byte{ 255 });

            gpu::ScatteringParameters scattering;
            scattering.atmosphereFromView[14] = 3;
            scattering.radiusScaleHeights = { 1.5f, 1, 10, 10 };
            scattering.mieRayleigh = { 2, 0, 0, 0 };
            scattering.lightColor = { 1, 0, 0, 0 };
            scattering.rings.ringFromSpace[13] = -1;
            scattering.rings.geometry = { 0.5f, 3, 1, footprint };
            scattering.rings.light = { 0, 1, 0, 0 };
            const std::array<gpu::AtmospherePipeline::DepthInterval, 1> intervals{
                gpu::AtmospherePipeline::DepthInterval{ 1, 5, 0, 1 },
            };
            encoder = context->device().CreateCommandEncoder();
            pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            REQUIRE(atmosphere.encode(encoder, target, scattering, std::numbers::pi_v<float> / 4,
                                       intervals, error, rings.get()));
            commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(target.readPixels(rendered, error));
            auto brightness = std::to_integer<int>(rendered[center]);
            CHECK(brightness > 0);
            CHECK(brightness < previousAtmosphere);
            previousAtmosphere = brightness;
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU combines colored lights and independent shadows before alpha blending")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, 0 }, { 0, 0, 1 }, { 2, 0 } },
        gpu::MeshVertex{ { -1, 3, 0 }, { 0, 0, 1 }, { 0, 2 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(9, 9, samples, error));
        gpu::LitMeshPipeline pipeline(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        options.alphaBlend = true;
        REQUIRE(pipeline.initialize(options, error));
        for (auto scenario : { 0, 1, 2, 3, 4, 5 })
        {
            CAPTURE(scenario);
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.viewFromModel[14] = -2;
            parameters.lightColor = { 0.25f, 0, 0 };
            parameters.additionalLightCount = 2;
            parameters.additionalLights[0].color = { 0, 0.5f, 0, 0 };
            parameters.additionalLights[1].color = { 0, 0, 0.25f, 0 };
            parameters.additionalLights[1].direction = { 0, 0, -1, 0 };
            std::array<int, 3> expected{ 64, 128, 0 };
            if (scenario == 1)
            {
                auto& shadow = parameters.additionalLights[0].eclipses.shadows[0];
                shadow.texGenS[3] = shadow.texGenT[3] = 0.5f;
                shadow.falloffDepth = { -1, 1, 0, 0 };
                expected[1] = 0;
            }
            else if (scenario == 2)
            {
                parameters.diffuseColor = { 0, 0, 0, 1 };
                parameters.specularColor = { 1, 1, 1 };
                parameters.specularPower = 32;
            }
            else if (scenario == 3)
            {
                parameters.diffuseColor = { 0, 0, 0, 1 };
                parameters.nightMap = true;
                parameters.emissiveColor = { 1, 1, 1 };
                expected = { 1, 1, 1 };
            }
            else if (scenario == 4)
            {
                parameters.additionalLightCount = 7;
                for (auto& source : parameters.additionalLights)
                {
                    source.direction = { 0, 0, 1, 0 };
                    source.color = { 0, 0.1f, 0, 0 };
                }
                expected[1] = 179;
            }
            else if (scenario == 5)
            {
                parameters.diffuseColor[3] = 0.5f;
                expected = { 32, 64, 0 };
            }
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (4 * 9 + 4) * 4;
            for (std::size_t channel = 0; channel < 3; ++channel)
                CHECK(std::abs(std::to_integer<int>(pixels[center + channel]) - expected[channel]) <= 1);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

#ifdef __APPLE__
TEST_CASE("WebGPU does not silently substitute an unavailable backend")
{
    std::string error;
    gpu::Context::Options options;
    options.backend = wgpu::BackendType::D3D12;
    auto context = gpu::Context::create(options, error);
    CHECK(context == nullptr);
    CHECK_FALSE(error.empty());
}
#endif

TEST_CASE("WebGPU reports validation errors and refuses further render target work")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(3, 7, 1, error));
    wgpu::BufferDescriptor invalid;
    invalid.size = 4;
    invalid.usage = wgpu::BufferUsage::None;
    auto buffer = context->device().CreateBuffer(&invalid);
    CHECK_FALSE(context->takeErrors().empty());
    CHECK_FALSE(context->healthy());
    CHECK_FALSE(target.resize(3, 7, 1, error));
    CHECK_FALSE(error.empty());
    std::vector<std::byte> pixels;
    CHECK_FALSE(target.readPixels(pixels, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("WebGPU resolves and reads tightly packed pixels after resize")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    std::vector<std::byte> pixels;
    CHECK_FALSE(target.readPixels(pixels, error));
    CHECK_FALSE(error.empty());

    for (auto samples : { 1u, 4u, 1u })
    {
        CAPTURE(samples);
        unsigned int width = samples == 4 ? 65 : 3;
        REQUIRE(target.resize(width, 7, samples, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0.25, 0.5, 0.75, 1.0 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        REQUIRE(target.readPixels(pixels, error));
        REQUIRE(pixels.size() == width * 7 * 4);
        for (std::size_t offset = 0; offset < pixels.size(); offset += 4)
        {
            CHECK(std::to_integer<int>(pixels[offset]) == 64);
            CHECK(std::to_integer<int>(pixels[offset + 1]) == 128);
            CHECK(std::to_integer<int>(pixels[offset + 2]) == 191);
            CHECK(std::to_integer<int>(pixels[offset + 3]) == 255);
        }
    }
    CHECK_FALSE(target.resize(0, 7, 1, error));
    CHECK_FALSE(target.resize(3, 7, 2, error));
    CHECK_FALSE(target.resize(context->limits().maxTextureDimension2D + 1, 7, 1, error));
    CHECK(target.width() == 3);
    CHECK(target.height() == 7);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU PSF star quads preserve falloff and independent draw uploads")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 1, error));
    gpu::StarField field(*context);
    REQUIRE(field.initialize(gpu::RenderTarget::ColorFormat, 1, error));
    gpu::StarField::Parameters parameters{
        .clipFromWorld = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 },
        .viewport = { 65, 65 },
        .pointRadius = 4.0f,
    };
    std::array<gpu::StarInstance, 1> stars{
        gpu::StarInstance{ { 0, 0, 0 }, 0.5f, { 1, 0, 0 } }
    };
    auto encoder = context->device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
    REQUIRE(field.draw(pass, stars, parameters, gpu::StarField::Mode::Point, error));
    stars[0].position[0] = 24.0f / 65.0f;
    stars[0].color = { 0, 1, 0 };
    parameters.pointRadius = 8.0f;
    REQUIRE(field.draw(pass, stars, parameters, gpu::StarField::Mode::Point, error));
    constexpr float shellX = 24.0f / 65.0f;
    stars[0].position = { -10 * shellX, 0, 10 * std::sqrt(1 - shellX * shellX) };
    stars[0].color = { 0, 0, 1 };
    parameters.pointRadius = 4;
    parameters.shellRadius = 1;
    REQUIRE(field.draw(pass, stars, parameters, gpu::StarField::Mode::Point, error));
    pass.End();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    auto channel = [&](unsigned int x, unsigned int y, unsigned int c)
    {
        return std::to_integer<int>(pixels[(y * 65 + x) * 4 + c]);
    };
    CHECK(channel(32, 32, 0) == 128);
    CHECK(channel(32, 32, 1) == 0);
    CHECK(channel(34, 32, 0) == 64);
    CHECK(channel(36, 32, 0) == 0);
    CHECK(channel(44, 32, 1) == 128);
    CHECK(channel(48, 32, 1) == 64);
    CHECK(channel(44, 32, 0) == 0);
    CHECK(std::abs(channel(20, 32, 2) - 128) <= 1);
    CHECK(std::abs(channel(22, 32, 2) - 64) <= 1);
    CHECK(channel(24, 32, 2) == 0);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU glow matches the PSF profile with limb fade")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 1, error));
    gpu::StarField field(*context);
    REQUIRE(field.initialize(gpu::RenderTarget::ColorFormat, 1, error));
    gpu::StarField::Parameters parameters{
        .clipFromWorld = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 },
        .viewport = { 65, 65 },
        .pointRadius = 4.0f,
    };
    std::array<gpu::StarInstance, 1> stars{
        gpu::StarInstance{ { 0, 0, 0 }, 2.0f, { 1, 0, 0 }, 0.5f, 2.0f }
    };
    auto encoder = context->device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
    REQUIRE(field.draw(pass, stars, parameters, gpu::StarField::Mode::Glow, error));
    pass.End();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    float a = 0.1f / 4.0f;
    float b = 1.0f / (std::acos(-1.0f) / 4.0f - a);
    auto profile = [&](float radius)
    {
        return std::min(std::pow((std::pow(2.0f, 0.4f) / radius - a) * b, 2.5f), 2.0f);
    };
    for (unsigned int radius : { 0u, 2u, 8u, 16u })
    {
        CAPTURE(radius);
        float expected = radius == 0 ? profile(2.0f) * 0.5f : profile(static_cast<float>(radius)) * 0.5f;
        auto actual = std::to_integer<int>(pixels[(32 * 65 + 32 + radius) * 4]);
        CHECK(std::abs(actual - static_cast<int>(std::lround(expected * 255))) <= 1);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU texture uploads preserve odd row widths and image orientation")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<unsigned char, 24> texels{
        255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255,
        0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255,
    };
    gpu::Texture2D::Options options;
    options.sRGB = false;
    options.mipmaps = false;
    auto texture = gpu::Texture2D::create(*context, 3, 2, std::as_bytes(std::span(texels)),
                                         options, error);
    REQUIRE(texture != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(3, 2, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(gpu::RenderTarget::ColorFormat, error));
    auto encoder = context->device().CreateCommandEncoder();
    REQUIRE(blitter.encode(encoder, texture->view(), target.colorView(), error));
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    CHECK(std::ranges::equal(pixels, std::as_bytes(std::span(texels))));
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU generates sRGB mipmaps by filtering in linear light")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<unsigned char, 32> texels{
        255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255,
        0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255,
    };
    auto texture = gpu::Texture2D::create(*context, 4, 2, std::as_bytes(std::span(texels)), {}, error);
    REQUIRE(texture != nullptr);
    wgpu::TextureViewDescriptor view;
    view.baseMipLevel = 2;
    view.mipLevelCount = 1;
    auto lastMip = texture->texture().CreateView(&view);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(1, 1, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(gpu::RenderTarget::ColorFormat, error));
    auto encoder = context->device().CreateCommandEncoder();
    REQUIRE(blitter.encode(encoder, lastMip, target.colorView(), error));
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    REQUIRE(pixels.size() == 4);
    for (unsigned int channel = 0; channel < 3; ++channel)
        CHECK(std::abs(std::to_integer<int>(pixels[channel]) - 128) <= 1);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU anisotropic material filtering preserves detail across unequal UV footprints")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    std::vector<std::byte> texels(64 * 64 * 4);
    for (unsigned int y = 0; y < 64; ++y)
        for (unsigned int x = 0; x < 64; ++x)
        {
            auto offset = (y * 64 + x) * 4;
            auto value = static_cast<std::byte>((y / 4) % 2 == 0 ? 0 : 255);
            texels[offset] = texels[offset + 1] = texels[offset + 2] = value;
            texels[offset + 3] = std::byte{ 255 };
        }
    const std::array<gpu::MeshVertex, 4> vertices{
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 1, -1, 0 }, { 0, 0, 1 }, { 8, 0 } },
        gpu::MeshVertex{ { 1, 1, 0 }, { 0, 0, 1 }, { 8, 1 } },
        gpu::MeshVertex{ { -1, 1, 0 }, { 0, 0, 1 }, { 0, 1 } },
    };
    const std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(32, 64, 1, error));
    gpu::LitMeshPipeline pipeline(*context);
    REQUIRE(pipeline.initialize({}, error));
    std::array<int, 2> contrast{};
    for (unsigned int i = 0; i < contrast.size(); ++i)
    {
        gpu::Texture2D::Options options;
        options.sRGB = false;
        options.anisotropy = i == 0 ? 1 : 16;
        auto texture = gpu::Texture2D::create(*context, 64, 64, texels, options, error);
        REQUIRE(texture != nullptr);
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        gpu::LitMeshPipeline::Parameters parameters;
        parameters.lighting = gpu::LitMeshPipeline::Parameters::Lighting::Unlit;
        REQUIRE(pipeline.draw(pass, *mesh, *texture, parameters, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        int low = 255, high = 0;
        for (unsigned int y = 8; y < 56; ++y)
        {
            int value = std::to_integer<int>(pixels[(y * 32 + 16) * 4]);
            low = std::min(low, value);
            high = std::max(high, value);
        }
        contrast[i] = high - low;
    }
    CHECK(contrast[0] < 4);
    CHECK(contrast[1] > 128);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU lit indexed meshes retain depth across passes and occlude stars")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -0.8f, -0.8f, 0 }, { 0, 0, 1 }, { 0, 1 } },
        gpu::MeshVertex{ { 0.8f, -0.8f, 0 }, { 0, 0, 1 }, { 1, 1 } },
        gpu::MeshVertex{ { 0, 0.8f, 0 }, { 0, 0, 1 }, { 0.5f, 0 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    const std::array<std::uint32_t, 3> invalidIndices{ 0, 1, 3 };
    CHECK(gpu::Mesh::create(*context, vertices, invalidIndices, error) == nullptr);
    CHECK_FALSE(error.empty());
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        gpu::RenderTarget target(*context);
        REQUIRE(target.resize(65, 65, samples, error));
        gpu::LitMeshPipeline pipeline(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        gpu::LitMeshPipeline::Parameters parameters;
        parameters.clipFromModel[14] = -0.5f;
        parameters.lightDirection = { std::sqrt(0.75f), 0, 0.5f };
        parameters.diffuseColor = { 1, 0, 0, 1 };
        auto encoder = context->device().CreateCommandEncoder();
        gpu::UniformArena uniforms(*context);
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
        parameters.clipFromModel[14] = 0.5f;
        parameters.lightDirection = { 0, 0, 1 };
        parameters.diffuseColor = { 0, 0, 1, 1 };
        // Cross an arena chunk boundary without changing the earlier red draw.
        for (unsigned int draw = 0; draw < 16; ++draw)
            REQUIRE(pipeline.draw(pass, *mesh, *white, parameters, error));
        pass.End();

        gpu::StarField field(*context);
        REQUIRE(field.initialize(gpu::RenderTarget::ColorFormat, samples, error));
        gpu::StarField::Parameters stars{
            .clipFromWorld = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 },
            .viewport = { 65, 65 },
            .pointRadius = 4,
        };
        const std::array<gpu::StarInstance, 1> instances{
            gpu::StarInstance{ { 0, 0, 0 }, 1, { 0, 1, 0 } },
        };
        pass = target.beginPass(encoder, { 1, 1, 1, 1 }, false);
        REQUIRE(field.draw(pass, instances, stars, gpu::StarField::Mode::Point, error));
        pass.End();
        uniforms.finish();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto center = (32 * 65 + 32) * 4;
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - 128) <= 1);
        CHECK(pixels[center + 1] == std::byte{ 0 });
        CHECK(pixels[center + 2] == std::byte{ 0 });
        CHECK(pixels[0] == std::byte{ 0 });

        const std::array<std::array<float, 4>, 4> colors{
            std::array<float, 4>{ 1, 0, 0, 1 },
            std::array<float, 4>{ 0, 1, 0, 1 },
            std::array<float, 4>{ 0, 0, 1, 1 },
            std::array<float, 4>{ 1, 1, 1, 1 },
        };
        std::array<std::unique_ptr<gpu::RenderTarget>, 4> pending;
        std::vector<gpu::StarInstance> pendingStars(4096, { { 10, 10, 0 }, 1, { 1, 1, 1 } });
        wgpu::CommandBuffer deferred;
        for (std::size_t frame = 0; frame < pending.size(); ++frame)
        {
            pending[frame] = std::make_unique<gpu::RenderTarget>(*context);
            REQUIRE(pending[frame]->resize(65, 65, samples, error));
            auto nextEncoder = context->device().CreateCommandEncoder();
            gpu::UniformArena nextUniforms(*context);
            auto nextPass = pending[frame]->beginPass(nextEncoder, { 0, 0, 0, 1 });
            parameters.clipFromModel[14] = -0.5f;
            parameters.lightDirection = { 0, 0, 1 };
            parameters.diffuseColor = colors[frame];
            REQUIRE(pipeline.draw(nextPass, *mesh, *white, parameters, error));
            pendingStars.front() = { { -0.8f, 0.8f, 0 }, 1,
                                     { colors[frame][0], colors[frame][1], colors[frame][2] } };
            REQUIRE(field.draw(nextPass, pendingStars, stars, gpu::StarField::Mode::Point, error));
            nextPass.End();
            nextUniforms.finish();
            auto nextCommands = nextEncoder.Finish();
            if (frame == 0)
                deferred = nextCommands;
            else
            {
                REQUIRE(nextUniforms.submit(nextCommands, error));
                CHECK_FALSE(nextUniforms.submit(nextCommands, error));
                CHECK_FALSE(error.empty());
            }
        }
        context->queue().Submit(1, &deferred);
        for (std::size_t frame = 0; frame < pending.size(); ++frame)
        {
            CAPTURE(frame);
            REQUIRE(pending[frame]->readPixels(pixels, error));
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                CHECK(std::to_integer<int>(pixels[center + channel]) ==
                      static_cast<int>(colors[frame][channel] * 255));
                int star = std::to_integer<int>(pixels[(6 * 65 + 6) * 4 + channel]);
                if (colors[frame][channel] > 0)
                    CHECK(star > 200);
                else
                    CHECK(star == 0);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}
