// SPDX-License-Identifier: GPL-2.0-or-later

#include "device.h"
#include "glshader.h"
#include "buffer.h"
#include "rendertarget.h"
#include "sampledtexture.h"
#include "sampler.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <limits>
#include <vector>
#include <celengine/glsupport.h>
#include <celrender/pipeline.h>
#include <celrender/rasterstate.h>

#include "compute.inc"

namespace celestia::gl
{
namespace
{

void clearAttachments(const gpu::PassLoad& load, gpu::PipelineStateCache& cache)
{
    // Attachment loads must not inherit write masks or disabled meter output.
    using gpu::Attachment;
    const auto clear = load.clear;
    const bool color = util::is_set(clear, Attachment::Color | Attachment::Meter);
    const bool stencil = util::is_set(clear, Attachment::Stencil);
    const bool depthMask = cache.depthMask();
    gpu::ColorMask colorMask{};
    std::array<GLenum, 2> drawBuffers{};
    GLint stencilMask{};
    if (color)
    {
        GLint first, second;
        glGetIntegerv(GL_DRAW_BUFFER0, &first);
        glGetIntegerv(GL_DRAW_BUFFER1, &second);
        drawBuffers = { static_cast<GLenum>(first), static_cast<GLenum>(second) };
        targetOperations().setMetering(util::is_set(clear, Attachment::Meter));
        colorMask = gpu::colorMask();
        gpu::setColorMask({ true, true, true, true });
    }
    if (stencil)
    {
        // glClear uses the front stencil write mask.
        glGetIntegerv(GL_STENCIL_WRITEMASK, &stencilMask);
        glStencilMaskSeparate(GL_FRONT, ~GLuint{0});
    }
    if (util::is_set(clear, Attachment::Depth))
        cache.setDepthMask(true);

    targetOperations().clearAttachments(clear, load.color);
    cache.setDepthMask(depthMask);
    if (stencil)
        glStencilMaskSeparate(GL_FRONT, static_cast<GLuint>(stencilMask));
    if (color)
    {
        gpu::setColorMask(colorMask);
        glDrawBuffers(drawBuffers.size(), drawBuffers.data());
    }
}

class CommandEncoder final : public gpu::CommandEncoder, private gpu::RenderPassEncoder
{
public:
    CommandEncoder(Device& device, gpu::PipelineStateCache* cache, bool transparentBackground, bool& passActive) :
        m_device(device), m_cache(cache), m_transparentBackground(transparentBackground), m_passActive(passActive)
    {
    }

    ~CommandEncoder() override
    {
        if (m_target || m_borrowed)
        {
            releaseTextures();
            m_passActive = false;
        }
    }

    gpu::RenderPassEncoder* beginRenderPass(const gpu::RenderPassDescriptor& pass) override
    {
        if (!m_cache || m_finished || m_passActive || !pass.target.binding().belongsTo(targetOperations()) ||
            util::is_set(pass.store.resolve, gpu::Attachment::Stencil))
            return nullptr;

        m_cache->removeScissor();
        if (!pass.target.beginPass({ .discard = pass.load.discard }))
            return nullptr;
        if (pass.load.clear != gpu::Attachment::None)
            clearAttachments(pass.load, *m_cache);
        m_passActive = true;
        m_target = &pass.target;
        m_store = pass.store;
        return this;
    }

    gpu::RenderPassEncoder* beginCurrentRenderPass() override
    {
        if (m_finished || m_passActive)
            return nullptr;
        m_passActive = true;
        m_borrowed = true;
        return this;
    }

    bool dispatch(const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work) override
    {
        return !m_finished && !m_passActive && dispatchCompute(m_device, pipeline, work);
    }

    bool prepareDraw(const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work) override
    {
        // Only the immediate caller can rebind the texture units used by compute.
        return m_borrowed && !m_pipeline && dispatchCompute(m_device, pipeline, work);
    }

    std::unique_ptr<gpu::CommandBuffer> finish() override
    {
        if (m_finished || m_target || m_borrowed)
            return nullptr;
        m_finished = true;
        return std::make_unique<gpu::CommandBuffer>();
    }

private:
    void setDepthRange(float nearDepth, float farDepth) override
    {
        targetOperations().setDepthRange(nearDepth, farDepth);
    }

    gpu::RenderTarget::Layout targetLayout() const override
    {
        // A borrowed GL pass has no format-dependent pipeline state.
        return m_target ? m_target->layout() : gpu::RenderTarget::Layout{};
    }

    bool setPipeline(const gpu::RenderPipeline& pipeline) override
    {
        if (!m_cache || (!m_borrowed && (!m_target || pipeline.target != m_target->layout()))
            || pipeline.transparentBackground != m_transparentBackground)
            return false;
        releaseTextures();
        m_cache->apply(pipeline.state, pipeline.transparentBackground);
        pipeline.program.use();
        m_pipeline = &pipeline;
        m_required = programBindings(pipeline.program);
        m_boundBlocks.clear();
        return true;
    }

    gpu::SampledTexture::Type textureType(unsigned int unit) const
    {
        using Type = gpu::SampledTexture::Type;
        return (m_required.volumeMask & (1u << unit)) ? Type::Volume : Type::Image2D;
    }

    bool acceptsTexture(gpu::TextureSlot slot, gpu::SampledTexture::Type type) const
    {
        return m_pipeline && slot.index() < std::numeric_limits<unsigned int>::digits
            && (m_required.textureMask & (1u << slot.index())) && textureType(slot.index()) == type;
    }

    bool bindSampler(gpu::TextureSlot slot, const gpu::SamplerState& sampler, gpu::SampledTexture::Type type)
    {
        const auto* state = dynamic_cast<const SamplerState*>(&sampler);
        if (!state || !acceptsTexture(slot, type))
            return false;
        glBindSampler(slot.index(), state->id);
        m_boundTextures |= 1u << slot.index();
        return true;
    }

    void releaseTextures()
    {
        // Legacy draws rely on texture-local filtering and wrapping.
        const bool restoreDefault = m_boundTextures > 1 || m_depthBound;
        if (m_depthBound)
        {
            if (m_required.multisampleDepth)
                m_required.depthTexture.clearMultisample();
            else
                m_required.depthTexture.clear2D();
            m_depthBound = false;
        }
        while (m_boundTextures)
        {
            const auto unit = static_cast<unsigned int>(std::countr_zero(m_boundTextures));
            glBindSampler(unit, 0);
            gpu::SampledTexture::unbind(textureType(unit), unit);
            m_boundTextures &= m_boundTextures - 1;
        }
        if (restoreDefault)
            gpu::TextureSlot::restoreDefault();
    }

    bool setColorTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source,
                         const gpu::SamplerState& sampler) override
    {
        if (m_target == &source || source.layout().color == gpu::RenderTarget::ColorFormat::None
            || !source.binding().belongsTo(targetOperations())
            || !bindSampler(slot, sampler, gpu::SampledTexture::Type::Image2D))
            return false;
        source.bindColor(slot);
        return true;
    }

    bool setMeterTexture(gpu::TextureSlot slot, const gpu::RenderTarget& source,
                         const gpu::SamplerState& sampler) override
    {
        if (m_target == &source || !source.hasMeter() || !source.binding().belongsTo(targetOperations())
            || !bindSampler(slot, sampler, gpu::SampledTexture::Type::Image2D))
            return false;
        source.bindMeter(slot);
        return true;
    }

    bool setDepthTexture(const gpu::RenderTarget& source) override
    {
        const auto slot = m_required.depthTexture;
        if (!m_pipeline || !slot.specified() || m_target == &source || !source.binding().belongsTo(targetOperations())
            || source.layout().depth == gpu::RenderTarget::DepthFormat::None
            || (m_required.multisampleDepth && !source.hasMultisampleDepth()))
            return false;

        glBindSampler(slot.index(), 0);
        if (m_required.multisampleDepth)
            source.bindMultisampleDepth(slot);
        else
            source.bindDepth(slot);
        m_depthBound = true;
        return true;
    }

    bool setDataTexture(gpu::TextureSlot slot, const gpu::DataTexture& source) override
    {
        const auto* texture = dynamic_cast<const DataTexture*>(&source);
        if (!texture || !texture->filterable() || !acceptsTexture(slot, gpu::SampledTexture::Type::Image2D))
            return false;
        glBindSampler(slot.index(), 0);
        texture->bind(slot);
        m_boundTextures |= 1u << slot.index();
        return true;
    }

    bool setTexture(gpu::TextureSlot slot, const gpu::SampledTexture& source,
                    const gpu::SamplerState& sampler) override
    {
        const auto* texture = dynamic_cast<const SampledTexture*>(&source);
        if (!texture || !bindSampler(slot, sampler, texture->type()))
            return false;
        texture->bind(slot);
        return true;
    }

    bool setUniformBuffer(unsigned int slot, const gpu::Buffer& buffer, std::size_t offset) override
    {
        if (!m_pipeline || buffer.type() != gpu::Buffer::Type::Uniform
            || !bindUniformBuffer(m_pipeline->program, slot, static_cast<const Buffer&>(buffer), offset))
            return false;
        if (std::find(m_boundBlocks.begin(), m_boundBlocks.end(), slot) == m_boundBlocks.end())
            m_boundBlocks.push_back(slot);
        return true;
    }

    bool trySetLineWidth(float width) override
    {
        if (width > gl::maxLineWidth)
            return false;
        gpu::setLineWidth(width);
        return true;
    }

    bool drawBound(gpu::VertexObject& vertices, const gpu::VertexObject::Draw& args) override
    {
        return m_borrowed && !m_pipeline && submitDraw(vertices, vertices.layout(), args);
    }

    bool draw(gpu::VertexObject& vertices, int instances, int first, unsigned int firstInstance) override
    {
        const auto layout = vertices.layout();
        if (!m_pipeline || m_required.textureMask != m_boundTextures || m_required.blockCount != m_boundBlocks.size()
            || m_required.depthTexture.specified() != m_depthBound
            || !m_pipeline->accepts(layout))
            return false;
        return submitDraw(vertices, layout, { layout.primitive, vertices.count(), first, instances, firstInstance });
    }

    bool submitDraw(gpu::VertexObject& vertices, const gpu::VertexObject::Layout& layout,
                    const gpu::VertexObject::Draw& args)
    {
        if (!vertices.created() || args.first < 0 || args.count < 0 || args.instances <= 0)
            return false;
        if (layout.indexType)
        {
            const auto* indices = dynamic_cast<const Buffer*>(layout.indexBuffer);
            if (!indices || !layout.containsIndices(indices->size(), args.first, args.count))
                return false;
        }
        // Direct-uniform callers own point-size state, including Lua's scoped restoration.
        const bool points = m_pipeline && args.primitive == gpu::VertexObject::Primitive::Points;
        if (points)
            gpu::setProgramPointSize(true);
        const bool drawn = issueDraw(vertices, args);
        if (points)
            gpu::setProgramPointSize(false);
        return drawn;
    }

    bool end() override
    {
        assert(m_target || m_borrowed);
        releaseTextures();
        bool ok = m_borrowed || m_target->endPass(m_store);
        m_borrowed = false;
        m_passActive = false;
        m_target = nullptr;
        m_pipeline = nullptr;
        return ok;
    }

    Device& m_device;
    gpu::PipelineStateCache* m_cache;
    const bool m_transparentBackground;
    bool& m_passActive;
    bool m_finished{ false };
    bool m_borrowed{ false };
    gpu::RenderTarget* m_target{};
    gpu::PassStore m_store;
    const gpu::RenderPipeline* m_pipeline{};
    ProgramBindings m_required;
    unsigned int m_boundTextures{};
    bool m_depthBound{ false };
    std::vector<unsigned int> m_boundBlocks;
};

} // namespace

std::unique_ptr<gpu::RenderPipeline>
Device::createRenderPipeline(const gpu::PipelineDescriptor& desc)
{
    return std::make_unique<gpu::RenderPipeline>(desc);
}

std::unique_ptr<gpu::CommandEncoder>
Device::createCommandEncoder(gpu::PipelineStateCache& cache, bool transparentBackground)
{
    return std::make_unique<CommandEncoder>(*this, &cache, transparentBackground, m_passActive);
}

gpu::RenderPassEncoder* Device::beginImmediatePass()
{
    if (!m_immediate)
        m_immediate = std::make_unique<CommandEncoder>(*this, nullptr, false, m_passActive);
    return m_immediate->beginCurrentRenderPass();
}

bool Device::submit(std::unique_ptr<gpu::CommandBuffer> commands)
{
    // GL issued the commands during encoding. Submission is not a flush or fence.
    return commands != nullptr;
}

} // namespace celestia::gl
