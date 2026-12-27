// SPDX-License-Identifier: GPL-2.0-or-later

#include "skylinerenderer.h"

#include <algorithm>

#include <celengine/render.h>
#include <celengine/shadermanager.h>

namespace celestia::render
{

void SkyLineRenderer::startUpdate(gpu::RenderPassEncoder& pass)
{
    startLineUpdate(pass);
}

void LineRenderer::startLineUpdate(gpu::RenderPassEncoder& pass)
{
    m_useTriangles = !pass.trySetLineWidth(rasterized_width());
    m_verticesTriangulated = m_useTriangles && m_primType == PrimType::LineStrip;
}

Eigen::Vector3f LineRenderer::lineWidths(bool marker) const
{
    // Native strips and markers use the unused AA parameters to resolve pixel-row ties.
    return m_useTriangles ? triangleWidths()
        : Eigen::Vector3f(0.0f, marker || m_primType == PrimType::LineStrip ? 0.5f * m_renderer.getViewportHeight() : 0.0f, 0.0f);
}

int LineRenderer::lineVertexFactor() const
{
    return !m_useTriangles ? 1 : m_primType == PrimType::Lines ? 3 : 2;
}

int SkyLineRenderer::stripVertexCount() const
{
    return static_cast<int>(m_verticesTriangulated ? m_verticesTr.size() / 2 : m_vertices.size());
}

void SkyLineRenderer::finishCurve()
{
    // Match the original per-orbit upload: only the curve's final strip gets tangent padding.
    if (m_verticesTriangulated)
        close_strip();
}

bool SkyLineRenderer::begin(gpu::RenderPassEncoder& pass, const Matrices& mvp,
                            SkyLineRenderer& pipelineOwner, std::size_t maxDraws)
{
    auto& device = m_renderer.device();
    if (!m_marker)
        m_offset = 0;
    if (m_stride == 0)
    {
        const auto alignment = device.uniformBufferOffsetAlignment();
        m_stride = (sizeof(m_params) + alignment - 1) / alignment * alignment;
    }
    if (m_offset + m_stride * maxDraws > m_capacity)
    {
        m_capacity = std::max(m_capacity * 2, m_offset + m_stride * maxDraws);
        m_uniform = device.createBuffer(gpu::Buffer::Type::Uniform, m_capacity, StorageType::Stream);
    }
    if (!m_uniform)
        return false;

    if (m_storageType == StorageType::Static)
        m_useTriangles = m_useTriangles || !pass.trySetLineWidth(rasterized_width());
    if (m_useTriangles)
        triangulate_and_segment();
    setup_vbo();

    auto& shaders = m_renderer.getShaderManager();
    const PipelineKey key{ pass.targetLayout(), m_renderer.getTransparentBackground(), m_useTriangles, m_multisampleDepth };
    auto& pipeline = pipelineOwner.m_pipeline;
    if (pipelineOwner.m_key != key)
    {
        pipelineOwner.m_key = key;
        pipeline.reset();
        auto options = m_useTriangles ? StaticShaderOptions::LineAsTriangles : StaticShaderOptions::None;
        const bool orbit = m_format == VertexFormat::P3F_C4UB;
        if (orbit)
            options |= StaticShaderOptions::Orbit;
        if (m_marker)
            options |= StaticShaderOptions::PreserveDepth;
        if (m_multisampleDepth)
            options |= StaticShaderOptions::MultisampleDepth;
        auto* program = shaders.getShader(StaticShader::SkyLine, options);
        if (!program)
            return false;
        const auto layout = (m_useTriangles ? m_trVO : m_lnVO).layout();
        pipeline = device.createRenderPipeline({
            program->shaderProgram(), layout, key.target, { .blend = gpu::Blend::Alpha, .depthTest = orbit },
            key.transparent, m_useTriangles });
    }
    if (!pipeline || !pass.setPipeline(*pipeline))
        return false;

    const auto widths = lineWidths(m_marker);
    m_params = { *mvp.modelview, *mvp.projection, *mvp.projection * *mvp.modelview,
                 Eigen::Vector4f::Zero(), widths.x(), widths.y(), widths.z(),
                 !m_marker && shaders.fisheyeEnabled() ? 1.0f : 0.0f, Eigen::Vector4f::Zero() };
    return true;
}

void SkyLineRenderer::drawMarker(gpu::RenderPassEncoder* pass, const Matrices& mvp, const Color& color,
                                 const gpu::VertexObject::Draw& lines, const gpu::RenderTarget* depth,
                                 const Eigen::Vector2f& origin, bool depthTest)
{
    if (!pass)
    {
        setHints(DISABLE_FISHEYE_TRANFORMATION);
        render(mvp, color, lines.count, lines.first);
        finish();
        return;
    }
    if (!begin(*pass, mvp) || !pass->setDepthTexture(*depth))
        return;
    m_params.annotation = { origin.x(), origin.y(), depthTest ? 1.f : 0.f, 0.f };
    draw(*pass, color, lines.count, lines.first);
}

void SkyLineRenderer::draw(gpu::RenderPassEncoder& pass, const Color& color, int count, int offset)
{
    if (count == 0)
        return;
    // Each marker has its own transform even when the color is unchanged.
    if (m_marker || m_offset == 0 || m_params.color != color.toVector4())
    {
        m_params.color = color.toVector4();
        const auto bytes = std::as_bytes(std::span{ &m_params, 1 });
        const bool recorded = m_renderer.device().requiresExplicitPasses();
        if (recorded)
            m_uniform->setSubData(m_offset, bytes);
        else
            m_uniform->setData(bytes, StorageType::Stream);
        if (!pass.setUniformBuffer(SkyLineParams::Slot, *m_uniform, recorded ? m_offset : 0))
            return;
        m_offset += m_stride;
    }
    auto& vertices = m_useTriangles ? m_trVO : m_lnVO;
    const int factor = lineVertexFactor();
    vertices.setCount(count * factor);
    static_cast<void>(pass.draw(vertices, 1, offset * factor));
}

} // namespace celestia::render
