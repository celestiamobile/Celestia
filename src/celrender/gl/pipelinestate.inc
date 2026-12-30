#include <celrender/pipeline.h>
#include <celrender/rasterstate.h>
#include <celrender/shaderprogram.h>

namespace celestia::gpu
{
namespace
{

void setBlend(Blend blend, bool transparentBackground)
{
    // Only source-over draws add coverage. Emission and atmospheric
    // transmission preserve destination alpha.
    switch (blend)
    {
    case Blend::Disabled:
        break;
    case Blend::Alpha:
    case Blend::PremultipliedAlpha:
        glBlendFuncSeparate(blend == Blend::Alpha ? GL_SRC_ALPHA : GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
                            transparentBackground ? GL_ONE : GL_ZERO,
                            transparentBackground ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE);
        break;
    case Blend::Additive:
    case Blend::AdditiveAlpha:
        glBlendFuncSeparate(blend == Blend::Additive ? GL_ONE : GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case Blend::Multiply:
        glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_ONE);
        break;
    case Blend::DualSource:
#ifdef GL_ES
        glBlendFuncSeparate(GL_ONE, GL_SRC1_COLOR_EXT, GL_ZERO, GL_ONE);
#else
        glBlendFuncSeparate(GL_ONE, GL_SRC1_COLOR, GL_ZERO, GL_ONE);
#endif
        break;
    }
}

} // namespace

void PipelineStateCache::bind(const PipelineDescriptor& pipeline)
{
    // GL applies the attachment layout at pass begin and the vertex layout at draw.
    apply(pipeline.state, pipeline.transparentBackground);
    pipeline.program.use();
}

void PipelineStateCache::apply(const PipelineState& state, bool transparentBackground) noexcept
{
    const bool blending = state.blend != Blend::Disabled;
    if (blending != m_blending)
    {
        if (blending)
            glEnable(GL_BLEND);
        else
            glDisable(GL_BLEND);
        m_blending = blending;
    }
    // Disabling blending leaves the configured factors intact.
    if (blending && (state.blend != m_state.blend || transparentBackground != m_transparentBackground))
    {
        setBlend(state.blend, transparentBackground);
        m_state.blend = state.blend;
        m_transparentBackground = transparentBackground;
    }
    if (state.depthTest != m_state.depthTest)
    {
        setDepthTest(state.depthTest);
        m_state.depthTest = state.depthTest;
    }
    setDepthMask(state.depthMask);
}

void PipelineStateCache::setDepthMask(bool enabled) noexcept
{
    if (enabled != m_state.depthMask)
    {
        glDepthMask(enabled ? GL_TRUE : GL_FALSE);
        m_state.depthMask = enabled;
    }
}

void PipelineStateCache::setScissor(int x, int y, int width, int height) noexcept
{
    if (!m_scissor)
    {
        setScissorEnabled(true);
        m_scissor = true;
    }
    glScissor(x, y, width, height);
}

void PipelineStateCache::removeScissor() noexcept
{
    if (m_scissor)
    {
        setScissorEnabled(false);
        m_scissor = false;
    }
}

void PipelineStateCache::setMultisample(bool enabled) noexcept
{
#ifndef GL_ES
    if (enabled != m_multisample)
    {
        if (enabled)
            glEnable(GL_MULTISAMPLE);
        else
            glDisable(GL_MULTISAMPLE);
        m_multisample = enabled;
    }
#else
    (void) enabled;
#endif
}

} // namespace celestia::gpu
