// Copyright (C) 2010-present, Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celengine/glsupport.h>
#include <celrender/gl/texturebinding.h>
#include <celrender/rendertarget.h>

namespace celestia::gl
{

gpu::TargetOperations& targetOperations();

class RenderTarget final : public gpu::RenderTarget
{
public:
    RenderTarget(GLuint width, GLuint height, Attachment, int samples, bool useFloatColor, bool reversed = false);
    ~RenderTarget() override;

    // Zero names the default framebuffer, not an empty binding.
    static gpu::TargetBinding framebuffer(GLuint id);
    bool beginPass(const gpu::PassLoad&) const override;
    bool endPass(const gpu::PassStore&) override;

    Layout layout() const override;
    bool isValid() const override { return m_status == GL_FRAMEBUFFER_COMPLETE; }
    bool isMultisample() const override { return m_msaaFboId != 0; }
    gpu::TargetBinding binding() const override
    {
        return isValid() ? framebuffer(isMultisample() ? m_msaaFboId : m_fboId) : gpu::TargetBinding{};
    }

    bool hasMeter() const override { return m_meterTexId != 0; }
    bool hasMultisampleDepth() const override { return m_msaaDepthTexId != 0; }
    void bindColor(gpu::TextureSlot slot) const override { bindTexture(slot, GL_TEXTURE_2D, m_colorTexId); }
    void bindDepth(gpu::TextureSlot slot) const override { bindTexture(slot, GL_TEXTURE_2D, m_depthTexId); }
    void bindShadowMap(gpu::TextureSlot slot) const override
    {
        bindDepth(slot);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    }
    void bindMultisampleDepth(gpu::TextureSlot slot) const override { bindTexture(slot, GL_TEXTURE_2D_MULTISAMPLE, m_msaaDepthTexId); }
    void bindMeter(gpu::TextureSlot slot) const override { bindTexture(slot, GL_TEXTURE_2D, m_meterTexId); }
    void bindForReadback() const override;
    bool resolve(Attachment) override;

private:
    DepthFormat m_depthFormat{ DepthFormat::None };
    GLenum depthInternalFormat() const;
    void generateColorTexture(GLuint &texture);
    GLenum attachDepthTexture(bool stencil);
    void generateFbo(Attachment);
    void generateMSAAFbo(Attachment);
    void cleanup();

    GLuint m_colorTexId{ 0 };
    GLuint m_depthTexId{ 0 };
    GLuint m_meterTexId{ 0 };
    GLuint m_fboId{ 0 };
    GLuint m_msaaFboId{ 0 };
    GLuint m_colorRboId{ 0 };
    GLuint m_depthRboId{ 0 };
    GLuint m_msaaDepthTexId{ 0 };
    GLuint m_meterRboId{ 0 };
    GLenum m_status{ GL_FRAMEBUFFER_UNSUPPORTED };
};

} // namespace celestia::gl
