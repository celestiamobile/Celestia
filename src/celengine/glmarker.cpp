// glmarker.cpp
//
// Copyright (C) 2019, Celestia Development Team
// Copyright (C) 2003, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cstddef>
#include <numbers>
#include <span>
#include <utility>

#include <celmath/mathlib.h>
#include <celmath/vecgl.h>
#include <celrender/buffer.h>
#include <celrender/vertexobject.h>
#include <celrender/skylinerenderer.h>
#include "marker.h"
#include "render.h"
#include "selectionpointer.h"

using celestia::engine::MarkerBatch;

namespace gpu = celestia::gpu;
namespace math = celestia::math;

using MarkerSymbol = celestia::engine::MarkerSymbol;

namespace
{
constexpr float pif = std::numbers::pi_v<float>;

#include "markers.inc"

Eigen::Matrix4f
markerModelView(const Matrices& m, float size, float scale)
{
    const float s = size / 2.0f * scale;
    return *m.modelview * math::scale(Eigen::Vector3f(s, s, 0));
}

template<typename Params>
bool bindParams(gpu::Device& device, gpu::RenderPassEncoder& pass, gpu::Buffer::SharedPtr& buffer,
                const Params& params, std::size_t offset = 0)
{
    if (!buffer)
        buffer = device.createBuffer(gpu::Buffer::Type::Uniform, sizeof(Params), gpu::Buffer::Usage::Stream);
    if (!buffer)
        return false;
    const auto bytes = std::as_bytes(std::span{ &params, 1 });
    if (device.requiresExplicitPasses())
        buffer->setSubData(offset, bytes);
    else
        buffer->setData(bytes, gpu::Buffer::Usage::Stream);
    return pass.setUniformBuffer(Params::Slot, *buffer, offset);
}

} // end unnamed namespace

void
Renderer::initializeMarkers()
{
    if (m_markerDataInitialized)
        return;

    auto bo = device().createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{FilledMarkersData}));
    m_markerVO->addVertexBuffer(bo, CelestiaGLProgram::VertexCoordAttributeIndex, 4,
                                gpu::VertexObject::DataType::Float);
    for (std::size_t i = 0; i < HollowMarkersData.size(); i += 2)
        m_hollowMarkerRenderer->addVertex(HollowMarkersData[i], HollowMarkersData[i+1]);
    m_markerDataInitialized = true;
}

/*! Draw an arrow at the view border pointing to an offscreen selection. This method
 *  should only be called when the selection lies outside the view frustum.
 */
void
Renderer::renderSelectionPointer(gpu::RenderPassEncoder& pass)
{
    if (!selectionPointerPosition)
        return;
    using Params = celestia::engine::SelectionPointerParams;
    constexpr float cursorDistance = 20.0f;
    Eigen::Vector3d position = *selectionPointerPosition;
    Eigen::Matrix3f cameraMatrix = getCameraOrientationf().conjugate().toRotationMatrix();
    Eigen::Vector3f u = cameraMatrix.col(0);
    Eigen::Vector3f v = cameraMatrix.col(1);
    double distance = position.norm();
    position *= cursorDistance / distance;

    float vfov = math::degToRad(fov);
    float h = std::tan(vfov / 2.0f);
    float w = h * getAspectRatio();
    float diag = std::hypot(h, w);

    Eigen::Vector3f posf = position.cast<float>() / cursorDistance;
    float x = u.dot(posf);
    float y = v.dot(posf);
    float c, s;
    math::sincos(std::atan2(y, x), s, c);

    float x0 = c * diag;
    float y0 = s * diag;
    float t = (std::abs(x0) < w) ? h / std::abs(y0) : w / std::abs(x0);
    x0 *= t;
    y0 *= t;

    initializeMarkers();

    const auto target = pass.targetLayout();
    const bool transparent = getTransparentBackground();
    if (!m_pointerPipeline || m_pointerPipeline->target != target ||
        m_pointerPipeline->transparentBackground != transparent)
    {
        auto* prog = shaderManager->getShader(StaticShader::SelPointer);
        if (!prog)
            return;
        m_pointerPipeline = device().createRenderPipeline({
            prog->shaderProgram(), m_markerVO->layout(), target, { .blend = gpu::Blend::Alpha }, transparent });
    }
    if (!m_pointerPipeline || !pass.setPipeline(*m_pointerPipeline))
        return;

    const Eigen::Matrix4f mv = getModelViewMatrix() * math::translate(Eigen::Vector3f(-cameraMatrix.col(2)));
    const Params params{ mv, getProjectionMatrix(), getProjectionMatrix() * mv,
                         Color(colors.SelectionCursor, 0.6f).toVector4(),
                         { u.x(), u.y(), u.z(), x0 }, { v.x(), v.y(), v.z(), y0 },
                         { pixelSize * getScaleFactor(), s, c, shaderManager->fisheyeEnabled() ? 1.0f : 0.0f } };
    if (bindParams(device(), pass, m_pointerParams, params))
        static_cast<void>(pass.draw(m_markerVO->setCount(SelPointerCount), 1, SelPointerOffset));
}

static Eigen::Vector3f
crosshairShape(float selectionSizeInPixels, double tsec, float scale)
{
    const float cursorMinRadius = 6.0f;
    const float cursorRadiusVariability = 4.0f;
    const float minCursorWidth = 7.0f;
    const float cursorPulsePeriod = 1.5f;

    float cursorRadius = selectionSizeInPixels + cursorMinRadius;
    const float tsecf = static_cast<float>(tsec);
    cursorRadius += cursorRadiusVariability
                    * (0.5f + 0.5f * std::sin(tsecf * 2.0f * pif / cursorPulsePeriod));

    // Enlarge the size of the cross hair sligtly when the selection
    // has a large apparent size
    float cursorGrow = std::clamp((selectionSizeInPixels - 10.0f) / 100.0f, 1.0f, 2.5f);
    return { cursorRadius, minCursorWidth * cursorGrow * scale, 2.0f * cursorGrow * scale };
}

void
Renderer::queueMarker(MarkerBatch& batch, MarkerSymbol symbol, float size, const Color &color, const Matrices &m)
{
    const auto draw = GetMarkerDraw(symbol, size);
    if (batch.count == batch.params.markers.size() || batch.draw.first != draw.first || draw.count == 0)
        flushMarkers(batch);

    initializeMarkers();
    const float scale = getScaleFactor();
    const bool crosshair = symbol == MarkerSymbol::Crosshair;
    const auto mv = crosshair ? *m.modelview : markerModelView(m, size, scale);
    if (draw.count == 0)
    {
        const auto lines = GetHollowMarkerDraw(symbol, size);
        if (lines.count != 0)
            m_hollowMarkerRenderer->drawMarker(m_annotationPass, {m.projection, &mv}, color, lines,
                                               m_annotationDepth, m_annotationOrigin, m_annotationState.depthTest);
        return;
    }

    auto& params = batch.params;
    if (batch.count == 0)
    {
        batch.draw = draw;
        params.shape = { 0.f, 0.f, 0.f, m_annotationState.depthTest ? 1.f : 0.f };
        params.viewOrigin = { m_annotationOrigin.x(), m_annotationOrigin.y(), crosshair ? 1.f : 0.f, 0.f };
        if (crosshair)
            params.shape.head<3>() = crosshairShape(size, realTime, scale);
        else if (m_annotationPass)
            params.shape.head<2>() = Eigen::Vector2f(0.5f * viewportWidth, 0.5f * viewportHeight);
    }
    params.markers[batch.count++] = { *m.projection * mv, color.toVector4() };
    // Crosshair instances select arms rather than independent markers.
    if (crosshair)
        flushMarkers(batch);
}

void
Renderer::drawMarkers(const MarkerBatch& batch, gpu::RenderPassEncoder& pass)
{

    auto options = StaticShaderOptions::None;
    if (m_annotationPass)
    {
        options = StaticShaderOptions::PreserveDepth;
        if (m_annotationDepth->hasMultisampleDepth())
            options |= StaticShaderOptions::MultisampleDepth;
    }
    else if (m_annotationDepth)
    {
        options = StaticShaderOptions::MultisampleDepth;
    }
    auto* prog = shaderManager->getShader(StaticShader::Crosshair, options);
    if (!prog)
        return;

    const auto target = pass.targetLayout();
    const bool transparent = getTransparentBackground();
    // Explicit display targets can be color-only; compare against scene depth in the fragment shader.
    const auto state = m_annotationPass ? PipelineState{ .blend = Blend::Alpha } : m_pipelineState.current();
    auto& pipeline = !state.depthTest ? m_foregroundCursor : state.depthMask ? m_sortedCursor : m_backgroundCursor;
    if (!pipeline || pipeline->target != target || pipeline->transparentBackground != transparent ||
        pipeline->state.blend != state.blend || pipeline->state.depthMask != state.depthMask ||
        &pipeline->program != &prog->shaderProgram())
    {
        pipeline = device().createRenderPipeline({
            prog->shaderProgram(), m_markerVO->layout(), target, state, transparent });
    }
    if (!pipeline || !pass.setPipeline(*pipeline) || (m_annotationDepth && !pass.setDepthTexture(*m_annotationDepth)))
        return;

    const auto& params = batch.params;
    const auto offset = m_crosshairOffset;
    if (m_annotationPass)
    {
        // Recorded draws need distinct ranges until the display pass is submitted.
        const auto alignment = device().uniformBufferOffsetAlignment();
        const auto stride = (sizeof(params) + alignment - 1) / alignment * alignment;
        if (offset == m_crosshairCapacity)
        {
            const auto capacity = std::max(2 * stride, 2 * m_crosshairCapacity);
            auto buffer = device().createBuffer(gpu::Buffer::Type::Uniform, capacity, gpu::Buffer::Usage::Stream);
            if (!buffer)
                return;
            m_crosshairParams = std::move(buffer);
            m_crosshairCapacity = capacity;
        }
        m_crosshairOffset += stride;
    }
    const auto& draw = batch.draw;
    if (bindParams(device(), pass, m_crosshairParams, params, offset))
        static_cast<void>(pass.draw(m_markerVO->setCount(draw.count), draw.instances * static_cast<int>(batch.count), draw.first));
}
