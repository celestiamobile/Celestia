// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "script.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <celutil/color.h>
#include "buffer.h"
#include "rendertarget.h"

namespace celestia::render::webgpu
{
namespace
{
using Graphics = engine::ScriptGraphics;

constexpr const char* Shader = R"wgsl(
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var filtering: sampler;
struct Sampling { address: vec4u, filtering: vec4u }
@group(0) @binding(2) var<uniform> sampling: Sampling;
struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}
@vertex fn vs(@location(0) position: vec4f, @location(1) uv: vec2f, @location(2) color: vec4f) -> Vertex {
    var result: Vertex;
    result.position = vec4f(position.xy, (position.z + position.w) * 0.5, position.w);
    result.uv = uv;
    result.color = color;
    return result;
}
fn texel(coordinates: vec2i, dimensions: vec2i, level: i32) -> vec4f {
    if ((sampling.address.x == 2u && (coordinates.x < 0 || coordinates.x >= dimensions.x)) ||
        (sampling.address.y == 2u && (coordinates.y < 0 || coordinates.y >= dimensions.y))) {
        return vec4f(0);
    }
    let wrapped = ((coordinates % dimensions) + dimensions) % dimensions;
    let clamped = clamp(coordinates, vec2i(0), dimensions - vec2i(1));
    let address = select(clamped, wrapped, sampling.address.xy == vec2u(1));
    return textureLoad(image, address, level);
}
fn borderLevel(uv: vec2f, level: i32, linear: bool) -> vec4f {
    let dimensions = vec2i(textureDimensions(image, level));
    if (!linear) {
        return texel(vec2i(floor(uv * vec2f(dimensions))), dimensions, level);
    }
    let position = uv * vec2f(dimensions) - vec2f(0.5);
    let base = vec2i(floor(position));
    let weight = fract(position);
    return mix(mix(texel(base, dimensions, level), texel(base + vec2i(1,0), dimensions, level), weight.x),
               mix(texel(base + vec2i(0,1), dimensions, level), texel(base + vec2i(1,1), dimensions, level), weight.x),
               weight.y);
}
@fragment fn fs(vertex: Vertex) -> @location(0) vec4f {
    let dimensions = vec2f(textureDimensions(image));
    let footprint = max(length(dpdx(vertex.uv) * dimensions), length(dpdy(vertex.uv) * dimensions));
    let lod = log2(max(footprint, 1e-10));
    let ordinary = textureSample(image, filtering, vertex.uv);
    if (all(sampling.address.xy != vec2u(2))) {
        return ordinary * vertex.color;
    }
    let linear = select(sampling.filtering.y != 0u, sampling.filtering.x != 0u, lod <= 0);
    let maximum = select(0.0, f32(textureNumLevels(image) - 1u), sampling.filtering.w != 0u);
    let level = clamp(lod, 0.0, maximum);
    var color: vec4f;
    if (sampling.filtering.z != 0u) {
        let low = floor(level);
        color = mix(borderLevel(vertex.uv, i32(low), linear),
                    borderLevel(vertex.uv, i32(min(low + 1, maximum)), linear), fract(level));
    } else {
        color = borderLevel(vertex.uv, i32(floor(level + 0.5)), linear);
    }
    return color * vertex.color;
}
)wgsl";

struct Vertex
{
    Eigen::Vector4f position;
    std::array<float, 2> uv;
    std::array<float, 4> color;
};

wgpu::BlendFactor blendFactor(Graphics::Blend value)
{
    switch (value)
    {
    case Graphics::Blend::Zero: return wgpu::BlendFactor::Zero;
    case Graphics::Blend::One: return wgpu::BlendFactor::One;
    case Graphics::Blend::SrcColor: return wgpu::BlendFactor::Src;
    case Graphics::Blend::OneMinusSrcColor: return wgpu::BlendFactor::OneMinusSrc;
    case Graphics::Blend::DstColor: return wgpu::BlendFactor::Dst;
    case Graphics::Blend::OneMinusDstColor: return wgpu::BlendFactor::OneMinusDst;
    case Graphics::Blend::SrcAlpha: return wgpu::BlendFactor::SrcAlpha;
    case Graphics::Blend::OneMinusSrcAlpha: return wgpu::BlendFactor::OneMinusSrcAlpha;
    case Graphics::Blend::DstAlpha: return wgpu::BlendFactor::DstAlpha;
    case Graphics::Blend::OneMinusDstAlpha: return wgpu::BlendFactor::OneMinusDstAlpha;
    case Graphics::Blend::SrcAlphaSaturate: return wgpu::BlendFactor::SrcAlphaSaturated;
    }
}
} // namespace

bool setScriptScissor(const wgpu::RenderPassEncoder& pass, const Graphics::Clip& clip, const RenderTarget& target)
{
    std::int64_t left = 0, bottom = 0, right = target.width(), top = target.height();
    if (clip)
    {
        left = std::clamp<std::int64_t>((*clip)[0], 0, target.width());
        bottom = std::clamp<std::int64_t>((*clip)[1], 0, target.height());
        right = std::clamp<std::int64_t>(std::int64_t((*clip)[0]) + (*clip)[2], left, target.width());
        top = std::clamp<std::int64_t>(std::int64_t((*clip)[1]) + (*clip)[3], bottom, target.height());
    }
    if (right == left || top == bottom)
        return false;
    pass.SetScissorRect(static_cast<unsigned int>(left), target.height() - static_cast<unsigned int>(top),
                        static_cast<unsigned int>(right - left), static_cast<unsigned int>(top - bottom));
    return true;
}

bool ScriptPipeline::draw(Graphics::Primitive primitive, std::span<const Graphics::Vertex> input,
                          const Graphics::Parameters& parameters, const wgpu::TextureView& texture,
                          const wgpu::Sampler& sampler, const Sampling& sampling, const Graphics::Clip& clip,
                          const RenderTarget& target, std::string& error)
{
    error.clear();
    if (!parameters.transform.allFinite() || !std::isfinite(parameters.pointSize) || parameters.pointSize <= 0 ||
        !std::isfinite(parameters.lineWidth) || parameters.lineWidth <= 0 || target.width() == 0 || target.height() == 0 ||
        input.size() > 16 || texture == nullptr || sampler == nullptr || !m_context.healthy())
    {
        error = "Invalid WebGPU script geometry, raster state, or texture.";
        return false;
    }
    std::vector<Vertex> source;
    for (const auto& value : input)
    {
        auto rgba = parameters.textured ? std::array<float, 4>{ 1, 1, 1, 1 } :
            parameters.vertexColors ? std::array<float, 4>{ value.r, value.g, value.b, value.a } : parameters.color;
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.u) || !std::isfinite(value.v) ||
            !std::ranges::all_of(rgba, [](float v) { return std::isfinite(v); }))
        {
            error = "Invalid WebGPU script vertex or color.";
            return false;
        }
        std::ranges::transform(rgba, rgba.begin(), [](float v) { return std::clamp(v, 0.0f, 1.0f); });
        auto linear = Color(rgba[0], rgba[1], rgba[2], rgba[3]).linearize(m_context.linearRendering()).toVector4();
        std::copy_n(linear.data(), 4, rgba.begin());
        Eigen::Vector4f position = parameters.transform * Eigen::Vector4f(value.x, value.y, 0, 1);
        if (!position.allFinite())
        {
            error = "The WebGPU script transform overflowed.";
            return false;
        }
        source.push_back({ position, { value.u, value.v }, rgba });
    }
    std::vector<Vertex> vertices;
    auto triangle = [&](std::size_t a, std::size_t b, std::size_t c)
    {
        vertices.insert(vertices.end(), { source[a], source[b], source[c] });
    };
    auto quad = [&](const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d)
    {
        vertices.insert(vertices.end(), { a, b, c, a, c, d });
    };
    auto line = [&](std::size_t start, std::size_t end)
    {
        Vertex a = source[start], b = source[end];
        // Clip the center line before perspective division and screen-space expansion.
        for (auto plane : { Eigen::Vector4f(1, 0, 0, 1), Eigen::Vector4f(-1, 0, 0, 1),
                            Eigen::Vector4f(0, 1, 0, 1), Eigen::Vector4f(0, -1, 0, 1),
                            Eigen::Vector4f(0, 0, 1, 1), Eigen::Vector4f(0, 0, -1, 1) })
        {
            float da = a.position.dot(plane), db = b.position.dot(plane);
            if (da < 0 && db < 0)
                return;
            if ((da < 0) != (db < 0))
            {
                float t = da / (da - db);
                Vertex intersection{ a.position + t * (b.position - a.position), {}, {} };
                for (std::size_t i = 0; i < 2; ++i)
                    intersection.uv[i] = a.uv[i] + t * (b.uv[i] - a.uv[i]);
                for (std::size_t i = 0; i < 4; ++i)
                    intersection.color[i] = a.color[i] + t * (b.color[i] - a.color[i]);
                (da < 0 ? a : b) = intersection;
            }
        }
        if (a.position.w() <= 0 || b.position.w() <= 0)
            return;
        Eigen::Vector2f viewport(target.width(), target.height());
        Eigen::Vector2f direction = (b.position.head<2>() / b.position.w() -
                                     a.position.head<2>() / a.position.w()).cwiseProduct(viewport);
        float length = direction.norm();
        if (length == 0)
            return;
        Eigen::Vector2f offset = Eigen::Vector2f(-direction.y(), direction.x()).cwiseQuotient(viewport) *
            (parameters.lineWidth / length);
        auto c = b, d = a;
        a.position.head<2>() += offset * a.position.w();
        b.position.head<2>() += offset * b.position.w();
        c.position.head<2>() -= offset * c.position.w();
        d.position.head<2>() -= offset * d.position.w();
        quad(a, b, c, d);
    };
    switch (primitive)
    {
    case Graphics::Primitive::Points:
        for (const auto& point : source)
        {
            if (point.position.w() <= 0 || (point.position.head<3>().array().abs() > point.position.w()).any())
                continue;
            Eigen::Vector2f offset(parameters.pointSize / target.width(), parameters.pointSize / target.height());
            auto a = point, b = point, c = point, d = point;
            a.position.head<2>() += Eigen::Vector2f(-offset.x(), -offset.y()) * point.position.w();
            b.position.head<2>() += Eigen::Vector2f(offset.x(), -offset.y()) * point.position.w();
            c.position.head<2>() += offset * point.position.w();
            d.position.head<2>() += Eigen::Vector2f(-offset.x(), offset.y()) * point.position.w();
            quad(a, b, c, d);
        }
        break;
    case Graphics::Primitive::Lines:
        for (std::size_t i = 0; i + 1 < source.size(); i += 2)
            line(i, i + 1);
        break;
    case Graphics::Primitive::LineLoop:
    case Graphics::Primitive::LineStrip:
        for (std::size_t i = 1; i < source.size(); ++i)
            line(i - 1, i);
        if (primitive == Graphics::Primitive::LineLoop && source.size() > 1)
            line(source.size() - 1, 0);
        break;
    case Graphics::Primitive::Triangles:
        for (std::size_t i = 0; i + 2 < source.size(); i += 3)
            triangle(i, i + 1, i + 2);
        break;
    case Graphics::Primitive::TriangleStrip:
        for (std::size_t i = 2; i < source.size(); ++i)
            triangle(i - 2, i - 1, i);
        break;
    case Graphics::Primitive::TriangleFan:
        for (std::size_t i = 2; i < source.size(); ++i)
            triangle(0, i - 1, i);
        break;
    }
    if (vertices.empty())
        return true;
    const Key key{ target.format(), target.samples(), parameters.blendEnabled, parameters.source, parameters.destination };
    auto& pipeline = m_pipelines[key];
    if (pipeline == nullptr)
    {
        wgpu::ShaderSourceWGSL code;
        code.code = Shader;
        wgpu::ShaderModuleDescriptor shaderDescriptor;
        shaderDescriptor.nextInChain = &code;
        auto shader = m_context.device().CreateShaderModule(&shaderDescriptor);
        const std::array<wgpu::VertexAttribute, 3> attributes{{
            { .format = wgpu::VertexFormat::Float32x4, .offset = offsetof(Vertex, position), .shaderLocation = 0 },
            { .format = wgpu::VertexFormat::Float32x2, .offset = offsetof(Vertex, uv), .shaderLocation = 1 },
            { .format = wgpu::VertexFormat::Float32x4, .offset = offsetof(Vertex, color), .shaderLocation = 2 },
        }};
        wgpu::VertexBufferLayout layout;
        layout.arrayStride = sizeof(Vertex);
        layout.attributeCount = attributes.size();
        layout.attributes = attributes.data();
        wgpu::BlendState blend;
        blend.color.srcFactor = blendFactor(parameters.source);
        blend.color.dstFactor = blendFactor(parameters.destination);
        blend.alpha.srcFactor = wgpu::BlendFactor::Zero;
        blend.alpha.dstFactor = wgpu::BlendFactor::One;
        wgpu::ColorTargetState color;
        color.format = target.format();
        color.blend = parameters.blendEnabled ? &blend : nullptr;
        wgpu::FragmentState fragment;
        fragment.module = shader;
        fragment.entryPoint = "fs";
        fragment.targetCount = 1;
        fragment.targets = &color;
        wgpu::RenderPipelineDescriptor descriptor;
        descriptor.vertex.module = shader;
        descriptor.vertex.entryPoint = "vs";
        descriptor.vertex.bufferCount = 1;
        descriptor.vertex.buffers = &layout;
        descriptor.fragment = &fragment;
        descriptor.multisample.count = target.samples();
        pipeline = m_context.device().CreateRenderPipeline(&descriptor);
        if (!m_context.healthy())
        {
            error = "Could not initialize the WebGPU script pipeline.";
            return false;
        }
    }
    auto buffer = uploadBuffer(m_context, std::as_bytes(std::span(vertices)), wgpu::BufferUsage::Vertex, error);
    if (buffer == nullptr)
        return false;
    auto uniforms = uploadBuffer(m_context, std::as_bytes(std::span(&sampling, 1)), wgpu::BufferUsage::Uniform, error);
    if (uniforms == nullptr)
        return false;
    std::array<wgpu::BindGroupEntry, 3> entries{};
    entries[0].binding = 0;
    entries[0].textureView = texture;
    entries[1].binding = 1;
    entries[1].sampler = sampler;
    entries[2].binding = 2;
    entries[2].buffer = uniforms;
    entries[2].size = sizeof(Sampling);
    wgpu::BindGroupDescriptor descriptor;
    descriptor.layout = pipeline.GetBindGroupLayout(0);
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    auto group = m_context.device().CreateBindGroup(&descriptor);
    auto encoder = m_context.device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, {}, false, false, false);
    if (setScriptScissor(pass, clip, target))
    {
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, group);
        pass.SetVertexBuffer(0, buffer);
        pass.Draw(static_cast<unsigned int>(vertices.size()));
    }
    pass.End();
    auto commands = encoder.Finish();
    m_context.queue().Submit(1, &commands);
    if (!m_context.healthy())
    {
        error = "WebGPU script rendering failed.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
