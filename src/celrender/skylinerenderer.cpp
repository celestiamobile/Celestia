// SPDX-License-Identifier: GPL-2.0-or-later

#include "skylinerenderer.h"

#include <celengine/render.h>
#include <celengine/shadermanager.h>

namespace celestia::render
{

void SkyLineRenderer::startUpdate(gpu::RenderPassEncoder& pass)
{
    m_useTriangles = !pass.trySetLineWidth(rasterized_width());
    m_verticesTriangulated = m_useTriangles && m_primType == PrimType::LineStrip;
}

bool SkyLineRenderer::begin(gpu::RenderPassEncoder& pass, const Matrices& mvp, std::size_t maxDraws)
{
    auto& device = m_renderer.device();
    if (m_stride == 0)
    {
        const auto alignment = device.uniformBufferOffsetAlignment();
        m_stride = (sizeof(m_params) + alignment - 1) / alignment * alignment;
        m_uniform = device.createBuffer(gpu::Buffer::Type::Uniform, m_stride * maxDraws, StorageType::Stream);
    }
    if (!m_uniform)
        return false;

    if (m_storageType == StorageType::Static)
        m_useTriangles = m_useTriangles || !pass.trySetLineWidth(rasterized_width());
    if (m_useTriangles)
        triangulate_and_segment();
    setup_vbo();

    auto& shaders = m_renderer.getShaderManager();
    const PipelineKey key{ pass.targetLayout(), m_renderer.getTransparentBackground(), m_useTriangles };
    if (m_key != key)
    {
        m_key = key;
        m_pipeline.reset();
        auto options = m_useTriangles ? StaticShaderOptions::LineAsTriangles : StaticShaderOptions::None;
        auto* program = shaders.getShader(StaticShader::SkyLine, options);
        if (!program)
            return false;
        const auto layout = (m_useTriangles ? m_trVO : m_lnVO).layout();
        m_pipeline = device.createRenderPipeline({
            program->shaderProgram(), layout, key.target, { .blend = gpu::Blend::Alpha }, key.transparent, m_useTriangles });
    }
    if (!m_pipeline || !pass.setPipeline(*m_pipeline))
        return false;

    // Native strips use the otherwise unused AA parameters to resolve pixel-row ties.
    const auto widths = m_useTriangles ? triangleWidths()
        : Eigen::Vector3f(0.0f, m_primType == PrimType::LineStrip ? 0.5f * m_renderer.getViewportHeight() : 0.0f, 0.0f);
    m_params = { *mvp.modelview, *mvp.projection, *mvp.projection * *mvp.modelview,
                 Eigen::Vector4f::Zero(), widths.x(), widths.y(), widths.z(), shaders.fisheyeEnabled() ? 1.0f : 0.0f };
    m_offset = 0;
    return true;
}

void SkyLineRenderer::draw(gpu::RenderPassEncoder& pass, const Color& color, int count, int offset)
{
    if (count == 0)
        return;
    // A global override shares a color, but distinct colors need separate recorded ranges.
    if (m_offset == 0 || m_params.color != color.toVector4())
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
    const int factor = !m_useTriangles ? 1 : m_primType == PrimType::Lines ? 3 : 2;
    vertices.setCount(count * factor);
    static_cast<void>(pass.draw(vertices, 1, offset * factor));
}

} // namespace celestia::render
