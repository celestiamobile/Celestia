// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <doctest.h>

#include <celrender/webgpu/buffer.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/texture.h>
#include <celrender/webgpu/virtualtexture.h>

#include "meshshader.h"

namespace
{

namespace gpu = celestia::render::webgpu;

struct Sampling
{
    std::array<float, 4> uv{ 0.25f, 0.5f, 0, 0 };
    std::array<float, 4> gradients{ 0.125f, 0, 0, 1.0f / 64 };
    // 0: material sampling; 1: original isotropic reference; 2: scalar ring filtering.
    std::array<std::uint32_t, 4> mode{};
};

class VirtualSampling
{
public:
    VirtualSampling()
    {
        context = gpu::Context::create({}, error);
        INFO(error);
        REQUIRE(context != nullptr);
        gpu::Texture2D::Options options;
        options.sRGB = false;
        atlas = gpu::Texture2D::createTileAtlas(*context, 64, 2, 2, options, error);
        REQUIRE(atlas != nullptr);

        // Exercise the production WGSL without the engine/resource-system dependencies.
        const std::string_view meshShader(gpu::MeshShader);
        std::string code(meshShader.substr(0, meshShader.find("struct EclipseShadow")));
        code += R"wgsl(
fn virtualNode(map: u32, index: u32) -> VirtualTextureNode { return ringTiles[index]; }
fn meshVirtualMaps() -> u32 { return 1u; }
)wgsl";
        const auto start = meshShader.find("fn virtualResident(");
        REQUIRE(start != std::string_view::npos);
        code += meshShader.substr(start, meshShader.find("fn direction(", start) - start);
        code += R"wgsl(
@group(0) @binding(0) var image: texture_2d_array<f32>;
@group(0) @binding(1) var filtering: sampler;
struct Sampling { uv: vec4f, gradients: vec4f, mode: vec4u, }
@group(0) @binding(2) var<uniform> sampling: Sampling;
@vertex fn testVertex(@builtin(vertex_index) index: u32) -> @builtin(position) vec4f {
    let positions = array<vec2f, 3>(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    return vec4f(positions[index], 0, 1);
}
@fragment fn testFragment(@builtin(position) position: vec4f) -> @location(0) vec4f {
    let uv = sampling.uv.xy + position.xy * sampling.uv.zw;
    let dx = sampling.gradients.xy;
    let dy = sampling.gradients.zw;
    if sampling.mode.x == 1u {
        let coordinate = virtualCoordinate(uv, ringTiles[0]);
        return sampleVirtualNode(image, filtering, virtualResident(0u, coordinate), coordinate, dx, dy);
    }
    if sampling.mode.x == 2u {
        return sampleRingTexture(image, filtering, uv, length(dx));
    }
    return sampleMapped(image, filtering, 0u, uv, dx, dy);
}
)wgsl";
        wgpu::ShaderSourceWGSL source;
        source.code = code.c_str();
        wgpu::ShaderModuleDescriptor shaderDescriptor;
        shaderDescriptor.nextInChain = &source;
        auto shader = context->device().CreateShaderModule(&shaderDescriptor);
        wgpu::ColorTargetState color;
        color.format = gpu::RenderTarget::ColorFormat;
        wgpu::FragmentState fragment;
        fragment.module = shader;
        fragment.entryPoint = "testFragment";
        fragment.targetCount = 1;
        fragment.targets = &color;
        wgpu::RenderPipelineDescriptor descriptor;
        descriptor.vertex.module = shader;
        descriptor.vertex.entryPoint = "testVertex";
        descriptor.fragment = &fragment;
        pipeline = context->device().CreateRenderPipeline(&descriptor);
        REQUIRE(pipeline != nullptr);

        nodes.resize(4);
        nodes[0].atlas[2] = 1;
        nodes[0].storage[3] = 1;
        nodes[1].rectangle = { 0, 0, 0.5f, 1 };
        nodes[2].rectangle = { 0.5f, 0, 0.5f, 1 };
        // Poison unused texels, including rectangular mip tails and adjacent atlas slots.
        for (unsigned int level = 0; level < 7; ++level)
        {
            const auto size = 128u >> level;
            std::vector<std::uint8_t> pixels(size * size * 4);
            for (std::size_t p = 0; p < pixels.size(); p += 4)
                pixels[p] = pixels[p + 2] = pixels[p + 3] = 255;
            for (unsigned int layer = 0; layer < 2; ++layer)
            {
                wgpu::TexelCopyTextureInfo destination;
                destination.texture = atlas->texture();
                destination.mipLevel = level;
                destination.origin.z = layer;
                wgpu::TexelCopyBufferLayout layout;
                layout.bytesPerRow = size * 4;
                layout.rowsPerImage = size;
                wgpu::Extent3D extent{ size, size, 1 };
                context->queue().WriteTexture(&destination, pixels.data(), pixels.size(), &layout, &extent);
            }
        }
    }

    void tile(unsigned int node, unsigned int slot, unsigned int width, unsigned int height,
              bool stripes, std::array<std::uint8_t, 4> color = { 255, 255, 255, 255 })
    {
        std::vector<std::byte> pixels(width * height * 4);
        for (unsigned int y = 0; y < height; ++y)
            for (unsigned int x = 0; x < width; ++x)
                for (unsigned int channel = 0; channel < 4; ++channel)
                    pixels[(y * width + x) * 4 + channel] = static_cast<std::byte>(
                        stripes && channel < 3 ? ((y / 4) % 2) * 255 : color[channel]);
        gpu::Texture2D::Options options;
        options.sRGB = false;
        auto texture = gpu::Texture2D::create(*context, width, height, pixels, options, error);
        REQUIRE(texture != nullptr);
        const auto levels = static_cast<unsigned int>(std::bit_width(std::max(width, height)));
        auto encoder = context->device().CreateCommandEncoder();
        for (unsigned int level = 0; level < levels; ++level)
        {
            wgpu::TexelCopyTextureInfo source;
            source.texture = texture->texture();
            source.mipLevel = level;
            wgpu::TexelCopyTextureInfo destination;
            destination.texture = atlas->texture();
            destination.mipLevel = level;
            const auto stride = 64u >> level;
            destination.origin = { (slot % 2) * stride, ((slot / 2) % 2) * stride, slot / 4 };
            wgpu::Extent3D extent{ std::max(1u, width >> level), std::max(1u, height >> level), 1 };
            encoder.CopyTextureToTexture(&source, &destination, &extent);
        }
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        nodes[node].atlas = { (slot % 2) * 0.5f, ((slot / 2) % 2) * 0.5f, 0.5f, float(levels - 1) };
        nodes[node].storage = { slot / 4, width, height, 0 };
    }

    std::vector<std::byte> render(const Sampling& sampling, unsigned int width = 1, unsigned int height = 1)
    {
        auto mapping = gpu::uploadBuffer(*context, std::as_bytes(std::span(nodes)), wgpu::BufferUsage::Storage, error);
        auto parameters = gpu::uploadBuffer(*context, std::as_bytes(std::span(&sampling, 1)),
                                           wgpu::BufferUsage::Uniform, error);
        REQUIRE(mapping != nullptr);
        REQUIRE(parameters != nullptr);
        std::array<wgpu::BindGroupEntry, 4> entries{};
        entries[0].binding = 0;
        entries[0].textureView = atlas->arrayView();
        entries[1].binding = 1;
        entries[1].sampler = atlas->sampler();
        entries[2].binding = 2;
        entries[2].buffer = parameters;
        entries[2].size = sizeof(Sampling);
        entries[3].binding = 21;
        entries[3].buffer = mapping;
        entries[3].size = nodes.size() * sizeof(gpu::VirtualTextureNode);
        wgpu::BindGroupDescriptor descriptor;
        descriptor.layout = pipeline.GetBindGroupLayout(0);
        descriptor.entryCount = entries.size();
        descriptor.entries = entries.data();
        auto group = context->device().CreateBindGroup(&descriptor);
        gpu::RenderTarget target(*context);
        REQUIRE(target.resize(width, height, 1, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 }, true, false, false);
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, group);
        pass.Draw(3);
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> result;
        REQUIRE(target.readPixels(result, error));
        CHECK(context->healthy());
        for (const auto& diagnostic : context->takeErrors())
            FAIL_CHECK(diagnostic);
        return result;
    }

    std::string error;
    std::unique_ptr<gpu::Context> context;
    std::unique_ptr<gpu::Texture2D> atlas;
    wgpu::RenderPipeline pipeline;
    std::vector<gpu::VirtualTextureNode> nodes;
};

} // namespace

TEST_CASE("WebGPU virtual anisotropy preserves detail and the 1x and scalar ring references")
{
    VirtualSampling fixture;
    fixture.tile(1, 0, 64, 64, true);
    fixture.tile(2, 1, 64, 64, true);
    Sampling sampling;
    sampling.uv = { 0.25f, 0, 0, 1.0f / 64 };
    auto isotropic = fixture.render(sampling, 1, 64);
    sampling.mode[0] = 1;
    CHECK(fixture.render(sampling, 1, 64) == isotropic);
    sampling.mode[0] = 2;
    auto ring = fixture.render(sampling, 1, 64);
    int previous = 0;
    for (unsigned int limit = 1; limit <= 16; ++limit)
    {
        CAPTURE(limit);
        fixture.nodes[0].storage[3] = limit;
        sampling.mode[0] = 0;
        auto pixels = fixture.render(sampling, 1, 64);
        int low = 255, high = 0;
        for (unsigned int y = 8; y < 56; ++y)
        {
            const auto value = std::to_integer<int>(pixels[y * 4]);
            low = std::min(low, value);
            high = std::max(high, value);
            CHECK(pixels[y * 4] == pixels[y * 4 + 1]);
            CHECK(pixels[y * 4] == pixels[y * 4 + 2]);
        }
        CHECK(high - low >= previous - 1);
        if (limit == 1)
            CHECK(high - low < 4);
        if (limit == 16)
            CHECK(high - low > 240);
        previous = high - low;
        sampling.mode[0] = 2;
        CHECK(fixture.render(sampling, 1, 64) == ring);
    }
    // Parallel/sheared derivatives still have a long principal axis.
    sampling.mode[0] = 0;
    sampling.gradients = { 0.125f, 0, 0.125f, 1.0f / 64 };
    auto pixels = fixture.render(sampling, 1, 64);
    CHECK(std::to_integer<int>(pixels[9 * 4]) < 40);
    CHECK(std::to_integer<int>(pixels[13 * 4]) > 215);
}

TEST_CASE("WebGPU virtual anisotropic taps resolve neighbors ancestors and wrap or clamp without atlas bleed")
{
    VirtualSampling fixture;
    fixture.tile(1, 0, 64, 64, false, { 255, 0, 0, 255 });
    fixture.tile(2, 5, 64, 64, false, { 0, 255, 0, 255 });
    fixture.nodes[0].storage[3] = 16;
    Sampling sampling;
    sampling.uv[0] = 0.5f;
    auto seam = fixture.render(sampling);
    CHECK(std::abs(std::to_integer<int>(seam[0]) - 128) <= 1);
    CHECK(std::abs(std::to_integer<int>(seam[1]) - 128) <= 1);
    CHECK(seam[2] == std::byte{ 0 });
    for (float u : { 0.0f, 1.0f, -1.0f, 2.0f })
    {
        CAPTURE(u);
        sampling.uv[0] = u;
        CHECK(fixture.render(sampling) == seam);
    }
    fixture.nodes[0].rectangle[0] = 1;
    sampling.uv[0] = 0;
    CHECK(fixture.render(sampling) == std::vector<std::byte>{ std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255} });
    sampling.uv[0] = 1;
    CHECK(fixture.render(sampling) == std::vector<std::byte>{ std::byte{0}, std::byte{255}, std::byte{0}, std::byte{255} });

    fixture.nodes[1].children[1] = 3;
    fixture.nodes[3].rectangle = { 0.25f, 0, 0.25f, 0.5f };
    fixture.tile(3, 2, 64, 64, false, { 0, 0, 255, 255 });
    sampling.uv = { 0.25f, 0.25f, 0, 0 };
    auto ancestor = fixture.render(sampling);
    CHECK(std::abs(std::to_integer<int>(ancestor[0]) - 128) <= 1);
    CHECK(ancestor[1] == std::byte{ 0 });
    CHECK(std::abs(std::to_integer<int>(ancestor[2]) - 128) <= 1);
    sampling.uv = { 0.375f, 0, 0, 0 };
    sampling.gradients = { 0, 0.125f, 1.0f / 128, 0 };
    CHECK(fixture.render(sampling) == ancestor);
    sampling.uv[1] = 1;
    CHECK(fixture.render(sampling) == ancestor);
    fixture.nodes[0].rectangle[1] = 1;
    sampling.uv[1] = 0;
    CHECK(fixture.render(sampling) == std::vector<std::byte>{ std::byte{0}, std::byte{0}, std::byte{255}, std::byte{255} });
    sampling.uv[1] = 1;
    CHECK(fixture.render(sampling) == std::vector<std::byte>{ std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255} });
    fixture.nodes[3].atlas[2] = 0;
    sampling.uv[1] = 0.25f;
    CHECK(fixture.render(sampling) == std::vector<std::byte>{ std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255} });
}

TEST_CASE("WebGPU virtual anisotropy retains rectangular mip tails and vertical addressing")
{
    VirtualSampling fixture;
    fixture.tile(1, 3, 64, 4, false, { 255, 255, 255, 255 });
    fixture.tile(2, 4, 4, 64, false, { 255, 255, 255, 255 });
    for (unsigned int limit : { 1u, 16u })
        for (float u : { 0.1f, 0.6f })
            for (float v : { -0.01f, 0.0f, 0.99f, 1.01f })
                for (bool clamp : { false, true })
                {
                    CAPTURE(limit);
                    CAPTURE(u);
                    CAPTURE(v);
                    CAPTURE(clamp);
                    fixture.nodes[0].storage[3] = limit;
                    fixture.nodes[0].rectangle[1] = clamp ? 1 : 0;
                    for (const auto& gradients : {
                        std::array{ 0.02f, 0.5f, 0.0f, 0.125f },
                        std::array{ 1.0f, 0.0f, 0.0f, 2.0f },
                        std::array{ 0.7f, 0.0f, 0.0f, 1.4f },
                    })
                    {
                        Sampling sampling;
                        sampling.uv = { u, v, 0, 0 };
                        sampling.gradients = gradients;
                        auto pixels = fixture.render(sampling);
                        CHECK(std::ranges::all_of(pixels, [](auto value) { return value == std::byte{255}; }));
                    }
                }
}
