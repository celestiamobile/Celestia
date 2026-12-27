// overlay.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <cmath>
#include <Eigen/Core>
#include <celmath/geomutil.h>
#include <celrender/vertexobject.h>
#include <celutil/color.h>
#include "overlay.h"
#include "overlayrenderer.h"
#include "annotationtext.h"
#include "rectangle.h"
#include "render.h"
#include "textlayout.h"

using namespace std;
using namespace Eigen;
using namespace celestia::engine;
namespace math = celestia::math;
namespace ttf = celestia::ttf;
namespace gpu = celestia::gpu;

OverlayRenderer::OverlayRenderer(Renderer& r) :
    renderer(r),
    quad(r.device().createVertexObject(gpu::VertexObject::Primitive::Triangles)),
    borders{ celestia::render::SkyLineRenderer(r, celestia::render::LineRenderer::PrimType::LineStrip),
             celestia::render::SkyLineRenderer(r, celestia::render::LineRenderer::PrimType::LineStrip) }
{
    quad.setCount(6);
    for (auto& border : borders)
    {
        border.addVertex(0, 0);
        border.addVertex(1, 0);
        border.addVertex(1, 1);
        border.addVertex(0, 1);
        border.addVertex(0, 0);
    }
}

void Renderer::beginOverlay(FramebufferObject& target)
{
    m_overlayRenderer->target = &target;
    m_overlayRenderer->next = 0;
    m_overlayRenderer->scriptVertex = 0;
    for (auto& border : m_overlayRenderer->borders)
        border.beginBorders();
    m_annotationText->offset = 0;
}

gpu::RenderPassEncoder* OverlayRenderer::pass()
{
    // A hidden HUD need not load and store the output again.
    if (target)
    {
        encoder = renderer.createCommandEncoder();
        if (encoder)
        {
            gpu::PassStore store;
            if (target->isMultisample())
                store = { .resolve = gpu::Attachment::Color, .preserveResolvedColor = true };
            active = encoder->beginRenderPass({ .target = *target, .store = store });
        }
        target = nullptr;
    }
    return active;
}

bool Renderer::endOverlay()
{
    auto& overlay = *m_overlayRenderer;
    // Even a hidden HUD must resolve the composed image before capture.
    if (overlay.target && overlay.target->isMultisample())
        overlay.pass();
    if (std::exchange(overlay.target, nullptr))
        return true;
    auto encoder = std::move(overlay.encoder);
    auto* pass = std::exchange(overlay.active, nullptr);
    return pass && pass->end() && device().submit(encoder->finish());
}

void OverlayRenderer::draw(const celestia::Rect& r, const Matrix4f& projection, const Matrix4f& model,
                           const gpu::SamplerState* sampler)
{
    if (r.tex && !r.tex->isSingleTile2D())
        return;
    auto* output = pass();
    if (!output)
        return;
    Matrix4f transform = math::translate(model, r.x, r.y, 0.0f);
    transform.col(0) *= r.w;
    transform.col(1) *= r.h;
    if (r.type == celestia::Rect::Type::BorderOnly)
    {
        auto& border = borders[r.lw > 1.0f];
        border.drawBorder(*output, { &projection, &transform }, r.colors[0], r.lw);
        return;
    }

    const bool textured = r.tex != nullptr;
    auto& pipeline = pipelines[textured];
    const auto layout = output->targetLayout();
    const bool transparent = renderer.getTransparentBackground();
    if (!pipeline || pipeline->target != layout || pipeline->transparentBackground != transparent)
    {
        auto options = textured ? StaticShaderOptions::BaseMap : StaticShaderOptions::None;
        auto* shader = renderer.getShaderManager().getShader(StaticShader::Overlay, options);
        if (!shader)
            return;
        pipeline = renderer.device().createRenderPipeline({
            shader->shaderProgram(), quad.layout(), layout, { .blend = gpu::Blend::Alpha }, transparent });
    }
    if (!pipeline || !output->setPipeline(*pipeline))
        return;
    if (textured)
    {
        auto* texture = r.tex->getTile(0, 0, 0).texture;
        if (!texture || !sampler || !output->setTexture(0, *texture, *sampler))
            return;
    }
    constexpr std::size_t PageSize = 32;
    const auto alignment = renderer.device().uniformBufferOffsetAlignment();
    const auto stride = (sizeof(OverlayParams) + alignment - 1) / alignment * alignment;
    const auto page = next / PageSize;
    if (page == uniforms.size())
        uniforms.push_back(renderer.device().createBuffer(gpu::Buffer::Type::Uniform, stride * PageSize,
                                                          gpu::Buffer::Usage::Stream));
    auto& buffer = uniforms[page];
    if (!buffer)
        return;
    OverlayParams params;
    // Match GL's lower-edge coverage without shifting the sampled image.
    params.uvOffset.setZero();
    auto halfPixel = [](float y) { return y - std::floor(y) == 0.5f; };
    if (r.h > 0.0f && (halfPixel(r.y) || halfPixel(r.y + r.h)))
    {
        transform(1, 3) -= 1.0f / 256.0f;
        params.uvOffset.y() = 1.0f / (256.0f * r.h);
    }
    params.mvp = projection * transform;
    for (std::size_t i = 0; i < r.colors.size(); ++i)
        params.colors[i] = (r.hasColors ? r.colors[i] : Color::White).toVector4();
    const auto offset = next++ % PageSize * stride;
    buffer->setSubData(offset, std::as_bytes(std::span{ &params, 1 }));
    if (output->setUniformBuffer(OverlayParams::Slot, *buffer, offset))
        static_cast<void>(output->draw(quad));
}

Overlay::Overlay(Renderer& r) :
    layout(make_unique<TextLayout>(r.getScreenDpi())),
    renderer(r)
{
}

void Overlay::begin()
{
    layout->setLayoutDirectionFollowTextAlignment(true);
    layout->setScreenDpi(renderer.getScreenDpi());

    projection = math::Ortho2D(0.0f, (float)windowWidth, 0.0f, (float)windowHeight);
    // ModelView is Identity

    if (renderer.device().requiresExplicitPasses())
        return;

    Renderer::PipelineState ps;
    ps.blend = Renderer::Blend::Alpha;
    ps.depthMask = true;
    renderer.setPipelineState(ps);
}

void Overlay::end()
{
}


void Overlay::setWindowSize(int w, int h)
{
    windowWidth = w;
    windowHeight = h;
}

void Overlay::setFont(const std::shared_ptr<ttf::TextureFont>& f)
{
    layout->setFont(f);
    if (renderer.device().requiresExplicitPasses())
        layout->setColor(textColor);
}

void Overlay::setTextAlignment(TextLayout::HorizontalAlignment halign)
{
    layout->setHorizontalAlignment(halign);
}

void Overlay::beginText()
{
    savePos();
    layout->begin(projection);
}

void Overlay::endText()
{
    layout->end();
    restorePos();
}

void Overlay::print(std::string_view s)
{
    layout->render(s);
}

void Overlay::drawRectangle(const celestia::Rect& r) const
{
    renderer.drawRectangle(r, FisheyeOverrideMode::Disabled, projection);
}

void Overlay::setColor(float r, float g, float b, float a)
{
    if (renderer.device().requiresExplicitPasses())
    {
        layout->flushLine();
        textColor = Color(r, g, b, a);
        layout->setColor(textColor);
        return;
    }
    layout->flush();
    renderer.device().setVertexConstant(CelestiaGLProgram::ColorAttributeIndex, r, g, b, a);
}

void Overlay::setColor(const Color& c)
{
    setColor(c, c.alpha());
}

void Overlay::setColor(const Color& c, float a)
{
    setColor(c.red(), c.green(), c.blue(), a);
}

void Overlay::moveBy(float dx, float dy)
{
    layout->moveRelative(dx, dy);
}

void Overlay::moveBy(int dx, int dy)
{
    layout->moveRelative(static_cast<float>(dx), static_cast<float>(dy));
}

void Overlay::savePos()
{
    posStack.push_back(layout->getCurrentPosition());
}

void Overlay::restorePos()
{
    if (!posStack.empty())
    {
        auto [x, y] = posStack.back();
        layout->moveAbsolute(x, y);
        posStack.pop_back();
    }
}
