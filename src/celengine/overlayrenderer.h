// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <vector>
#include <celrender/skylinerenderer.h>

namespace celestia
{
class Rect;

namespace engine
{
struct OverlayParams
{
    static constexpr unsigned int Slot = 1;
    Eigen::Matrix4f mvp;
    std::array<Eigen::Vector4f, 4> colors;
    Eigen::Vector4f uvOffset;
};
static_assert(sizeof(OverlayParams) == 144);

struct OverlayRenderer
{
    explicit OverlayRenderer(Renderer&);
    gpu::RenderPassEncoder* pass();
    void draw(const Rect&, const Eigen::Matrix4f&, const Eigen::Matrix4f&, const gpu::SamplerState*);

    Renderer& renderer;
    gpu::RenderTarget* target{};
    std::unique_ptr<gpu::CommandEncoder> encoder;
    gpu::RenderPassEncoder* active{};
    gpu::VertexObject quad;
    std::array<std::unique_ptr<gpu::RenderPipeline>, 2> pipelines;
    std::vector<gpu::Buffer::SharedPtr> uniforms;
    std::size_t next{};
    std::size_t scriptVertex{};
    std::array<render::SkyLineRenderer, 2> borders;
};
}
}
