// framebuffer.cpp
//
// Copyright (C) 2010-2020, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <celrender/gl/rendertarget.h>
#include <celrender/gl/device.h>

#include <algorithm>
#include <array>

#include <celutil/logger.h>
#include <celrender/gl/readback.inc>

namespace
{

inline bool
hasTextureStorage()
{
#ifdef GL_ES
    return true;
#else
    return celestia::gl::checkVersion(celestia::gl::GL_4_2)
        || celestia::gl::ARB_texture_storage;
#endif
}

// glInvalidateFramebuffer: core in GLES 3.0 and desktop GL 4.3 (or via GL_ARB_invalidate_subdata).
inline bool
hasInvalidateFramebuffer()
{
#ifdef GL_ES
    return true;
#else
    return celestia::gl::checkVersion(celestia::gl::GL_4_3)
        || celestia::gl::ARB_invalidate_subdata;
#endif
}

inline void
invalidateAttachments(GLenum target, GLsizei count, const GLenum *tokens)
{
    if (!hasInvalidateFramebuffer() || count == 0)
        return;
    glInvalidateFramebuffer(target, count, tokens);
}

void
discardAttachments(celestia::gpu::Attachment attachments)
{
    using celestia::gpu::Attachment;
    using celestia::util::is_set;
    std::array<GLenum, 4> tokens{};
    GLsizei count = 0;
    if (is_set(attachments, Attachment::Color))
        tokens[count++] = GL_COLOR_ATTACHMENT0;
    if (is_set(attachments, Attachment::Depth))
        tokens[count++] = GL_DEPTH_ATTACHMENT;
    if (is_set(attachments, Attachment::Stencil))
        tokens[count++] = GL_STENCIL_ATTACHMENT;
    if (is_set(attachments, Attachment::Meter))
        tokens[count++] = GL_COLOR_ATTACHMENT1;
    invalidateAttachments(GL_DRAW_FRAMEBUFFER, count, tokens.data());
}

} // namespace

namespace celestia::gl
{

std::unique_ptr<gpu::RenderTarget>
Device::createRenderTarget(unsigned int width, unsigned int height, gpu::Attachment attachments, int samples, bool useFloatColor)
{
    return std::make_unique<gl::RenderTarget>(width, height, attachments, samples, useFloatColor, reversedDepth());
}

namespace
{

using gpu::Attachment;
using gpu::PassLoad;
using gpu::TargetBinding;

class Framebuffers final : public gpu::TargetOperations
{
public:
    using TargetOperations::makeBinding;
    TargetBinding current() override;
    int depthBits(std::uintptr_t) const override;
    int currentSamples() const override;
#if defined(GL_ES) && !defined(__EMSCRIPTEN__)
    bool deferPresentation(TargetBinding target) const override { return target == RenderTarget::framebuffer(0); }
#endif
    bool supportsDirectReadback(std::uintptr_t) const override;
    bool bind(std::uintptr_t, bool drawOnly) override;
    bool beginPass(std::uintptr_t, const PassLoad&) override;
    void setMetering(bool) override;
    void setViewport(int, int, int, int) override;
    std::array<float, 2> depthRange() const override;
    void setDepthRange(float, float) override;
    void clearAttachments(Attachment, const std::array<float, 4>&) override;
};

Framebuffers framebuffers;

TargetBinding
Framebuffers::current()
{
    GLint id;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &id);
    return makeBinding(static_cast<GLuint>(id));
}

int
Framebuffers::depthBits(std::uintptr_t id) const
{
    const GLenum attachment = id == 0 ? GL_DEPTH : GL_DEPTH_ATTACHMENT;
    GLint type = GL_NONE;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment,
                                         GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
    if (type == GL_NONE)
        return 0;
    GLint bits = 0;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment,
                                         GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &bits);
    return bits;
}

int
Framebuffers::currentSamples() const
{
    GLint samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    return std::max(1, samples);
}

bool
Framebuffers::supportsDirectReadback(std::uintptr_t id) const
{
    if (id == 0)
        return true;

    // Multisample storage requires a resolve even with a single sample.
    GLint buffers = 0;
    glGetIntegerv(GL_SAMPLE_BUFFERS, &buffers);
    return buffers == 0;
}

bool
Framebuffers::bind(std::uintptr_t id, bool drawOnly)
{
    glBindFramebuffer(drawOnly ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER, static_cast<GLuint>(id));
    return true;
}

void
Framebuffers::setMetering(bool enabled)
{
    constexpr std::array<GLenum, 2> buffers{ GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
    glDrawBuffers(enabled ? buffers.size() : 1, buffers.data());
}

void
Framebuffers::setViewport(int x, int y, int width, int height)
{
    glViewport(x, y, width, height);
}

std::array<float, 2>
Framebuffers::depthRange() const
{
    std::array<float, 2> range;
    glGetFloatv(GL_DEPTH_RANGE, range.data());
    return range;
}

void
Framebuffers::setDepthRange(float nearDepth, float farDepth)
{
    glDepthRange(nearDepth, farDepth);
}

bool
Framebuffers::beginPass(std::uintptr_t id, const PassLoad& load)
{
    bind(id, false);
    // Attachment tokens are invalid on the default framebuffer. Discard is a hint.
    if (load.discard != Attachment::None && id != 0)
        discardAttachments(load.discard);
    clearAttachments(load.clear, load.color);
    return true;
}

void
Framebuffers::clearAttachments(Attachment clear, const std::array<float, 4>& color)
{
    if (util::is_set(clear, Attachment::Color))
        glClearBufferfv(GL_COLOR, 0, color.data());
    if (util::is_set(clear, Attachment::Meter))
        glClearBufferfv(GL_COLOR, 1, color.data());
    GLbitfield mask = 0;
    if (util::is_set(clear, Attachment::Depth))
        mask |= GL_DEPTH_BUFFER_BIT;
    if (util::is_set(clear, Attachment::Stencil))
        mask |= GL_STENCIL_BUFFER_BIT;
    if (mask != 0)
        glClear(mask);
}

} // namespace

gpu::TargetOperations& targetOperations() { return framebuffers; }
gpu::TargetOperations& Device::targets() { return framebuffers; }
gpu::TargetBinding RenderTarget::framebuffer(GLuint id) { return framebuffers.makeBinding(id); }

bool
RenderTarget::beginPass(const gpu::PassLoad& load) const
{
    if (!binding().beginPass(load))
        return false;
    framebuffers.setViewport(0, 0, m_width, m_height);
    return true;
}

bool
RenderTarget::endPass(const gpu::PassStore& store)
{
    // Tile GPUs can skip storing unused depth/stencil only before the first blit.
    if (store.discard != Attachment::None)
        discardAttachments(store.discard);
    return store.resolve == Attachment::None || resolve(store.resolve);
}

RenderTarget::RenderTarget(GLuint width, GLuint height, Attachment attachments, int samples, bool useFloatColor, bool reversed) :
    gpu::RenderTarget(width, height, samples, useFloatColor),
    m_depthFormat(selectDepthFormat(attachments, reversed))
{
    if (attachments == Attachment::None)
        return;

    // Auxiliary targets can be allocated while the read and draw bindings differ.
    GLint read, draw;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    generateFbo(attachments);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
}

RenderTarget::~RenderTarget()
{
    cleanup();
}

RenderTarget::Layout
RenderTarget::layout() const
{
    const auto color = m_useFloatColor ? ColorFormat::RGBA16F : ColorFormat::RGBA8;
    return { m_colorTexId ? color : ColorFormat::None,
             hasMeter() ? color : ColorFormat::None,
             m_depthFormat, isMultisample() ? m_samples : 1 };
}

void
RenderTarget::bindForReadback() const
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fboId);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
}

void
RenderTarget::generateColorTexture(GLuint &texture)
{
    // Create and bind the texture
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

    // Clamp to edge
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Set the texture dimensions
    GLenum format = GL_RGBA;
    GLint internalFormat = m_useFloatColor ? GL_RGBA16F : GL_RGBA8;
#ifdef GL_ES
    GLenum type = m_useFloatColor ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE;
#else
    GLenum type = m_useFloatColor ? GL_FLOAT : GL_UNSIGNED_BYTE;
#endif
    if (hasTextureStorage())
        glTexStorage2D(GL_TEXTURE_2D, 1, internalFormat, m_width, m_height);
    else
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, m_width, m_height, 0, format, type, nullptr);

    // Unbind the texture
    glBindTexture(GL_TEXTURE_2D, 0);
}


GLenum
RenderTarget::depthInternalFormat() const
{
    switch (m_depthFormat)
    {
    case DepthFormat::Depth24: return GL_DEPTH_COMPONENT24;
    case DepthFormat::Depth24Stencil8: return GL_DEPTH24_STENCIL8;
    case DepthFormat::Depth32Float: return GL_DEPTH_COMPONENT32F;
    case DepthFormat::Depth32FloatStencil8: return GL_DEPTH32F_STENCIL8;
    default: return GL_NONE;
    }
}

GLenum
RenderTarget::attachDepthTexture(bool stencil)
{
    // Create and bind the texture
    glGenTextures(1, &m_depthTexId);
    glBindTexture(GL_TEXTURE_2D, m_depthTexId);

#ifndef GL_ES
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
#endif

    // Raw depth sampling requires nearest filtering on GLES.
    GLint filter = m_colorTexId != 0 ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);

    // Clamp to edge
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Set the texture dimensions
    const GLenum internalFormat = depthInternalFormat();
    if (hasTextureStorage())
    {
        glTexStorage2D(GL_TEXTURE_2D, 1, internalFormat, m_width, m_height);
    }
    else
    {
        const bool floating = internalFormat == GL_DEPTH32F_STENCIL8 || internalFormat == GL_DEPTH_COMPONENT32F;
        const GLenum type = floating ? (stencil ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : GL_FLOAT)
                                     : (stencil ? GL_UNSIGNED_INT_24_8 : GL_UNSIGNED_INT);
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, m_width, m_height, 0,
                     stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT, type, nullptr);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                           GL_TEXTURE_2D, m_depthTexId, 0);
    return glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
}

void
RenderTarget::generateFbo(Attachment attachments)
{
    bool useRenderbufferMSAA = m_samples > 1 && celestia::util::is_set(attachments, Attachment::Color);

    // Create the texture-based FBO (resolve target for renderbuffer MSAA,
    // or the sole FBO for non-MSAA paths).
    glGenFramebuffers(1, &m_fboId);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fboId);

#ifndef GL_ES
    glReadBuffer(GL_NONE);
#endif

    if (celestia::util::is_set(attachments, Attachment::Color))
    {
        generateColorTexture(m_colorTexId);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_colorTexId, 0);

        if (celestia::util::is_set(attachments, Attachment::Meter))
        {
            generateColorTexture(m_meterTexId);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m_meterTexId, 0);
            constexpr std::array<GLenum, 2> buffers{ GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
            glDrawBuffers(buffers.size(), buffers.data());
        }

        m_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (m_status != GL_FRAMEBUFFER_COMPLETE)
        {
            cleanup();
            return;
        }
    }
#ifndef GL_ES
    else
    {
        // Depth-only rendering; no color buffer.
        glDrawBuffer(GL_NONE);
    }
#endif

    if (useRenderbufferMSAA)
        generateMSAAFbo(attachments);

    // The display pass normally samples multisample depth directly.
    if (m_msaaDepthTexId == 0 && celestia::util::is_set(attachments, Attachment::Depth))
    {
        m_status = attachDepthTexture(celestia::util::is_set(attachments, Attachment::Stencil));
        if (m_status != GL_FRAMEBUFFER_COMPLETE)
        {
            cleanup();
            return;
        }
    }
}

void
RenderTarget::generateMSAAFbo(Attachment attachments)
{
    // Create an MSAA FBO. The scene is rendered here;
    // resolve() blits the color buffer to the texture-based m_fboId afterward.
    // Clamp the requested sample count to what the driver actually supports.
    // This avoids the most common reason for glCheckFramebufferStatus failure.
    GLint maxSamples = 1;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    if (m_samples > maxSamples)
        m_samples = maxSamples;

    glGenFramebuffers(1, &m_msaaFboId);
    glBindFramebuffer(GL_FRAMEBUFFER, m_msaaFboId);

    if (celestia::util::is_set(attachments, Attachment::Color))
    {
        glGenRenderbuffers(1, &m_colorRboId);
        glBindRenderbuffer(GL_RENDERBUFFER, m_colorRboId);
        GLenum fmt = m_useFloatColor ? GL_RGBA16F : GL_RGBA8;
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, fmt, m_width, m_height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_colorRboId);
        if (celestia::util::is_set(attachments, Attachment::Meter))
        {
            glGenRenderbuffers(1, &m_meterRboId);
            glBindRenderbuffer(GL_RENDERBUFFER, m_meterRboId);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, fmt, m_width, m_height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, m_meterRboId);
            constexpr std::array<GLenum, 2> buffers{ GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
            glDrawBuffers(buffers.size(), buffers.data());
        }
    }

    if (celestia::util::is_set(attachments, Attachment::Depth))
    {
        const bool stencil = celestia::util::is_set(attachments, Attachment::Stencil);
        if (stencil && m_samples <= celestia::gl::maxDepthTextureSamples)
        {
            glGenTextures(1, &m_msaaDepthTexId);
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, m_msaaDepthTexId);
#ifdef GL_ES
            auto storage = celestia::gl::texStorage2DMultisampleANGLE;
            if (storage == nullptr)
                storage = glTexStorage2DMultisample;
            storage(GL_TEXTURE_2D_MULTISAMPLE, m_samples, depthInternalFormat(), m_width, m_height, GL_TRUE);
#else
            glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, m_samples, depthInternalFormat(),
                                    m_width, m_height, GL_TRUE);
#endif
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                                   GL_TEXTURE_2D_MULTISAMPLE, m_msaaDepthTexId, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            {
                celestia::util::GetLogger()->warn("MSAA depth texture unavailable; using a renderbuffer.\n");
                glDeleteTextures(1, &m_msaaDepthTexId);
                m_msaaDepthTexId = 0;
            }
        }
        if (m_msaaDepthTexId == 0)
        {
            glGenRenderbuffers(1, &m_depthRboId);
            glBindRenderbuffer(GL_RENDERBUFFER, m_depthRboId);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, depthInternalFormat(),
                                             m_width, m_height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                                      GL_RENDERBUFFER, m_depthRboId);
        }
    }

    m_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    // Drivers may round up to the next supported sample count.
    if (m_status == GL_FRAMEBUFFER_COMPLETE)
        m_samples = framebuffers.currentSamples();
    glBindFramebuffer(GL_FRAMEBUFFER, m_fboId);

    if (m_status != GL_FRAMEBUFFER_COMPLETE)
    {
        celestia::util::GetLogger()->warn("Unable to create {}x MSAA framebuffer (status {:#x}); "
                                          "falling back to single-sample rendering.\n",
                                          m_requestedSamples, m_status);
        // MSAA FBO creation failed; clean up MSAA resources and fall back to
        // the texture-based FBO without MSAA.
        glDeleteFramebuffers(1, &m_msaaFboId);
        m_msaaFboId = 0;
        if (m_msaaDepthTexId != 0)
        {
            glDeleteTextures(1, &m_msaaDepthTexId);
            m_msaaDepthTexId = 0;
        }
        if (m_colorRboId != 0)
        {
            glDeleteRenderbuffers(1, &m_colorRboId);
            m_colorRboId = 0;
        }
        if (m_depthRboId != 0)
        {
            glDeleteRenderbuffers(1, &m_depthRboId);
            m_depthRboId = 0;
        }
        m_samples = 1;
        if (m_meterRboId != 0)
        {
            glDeleteRenderbuffers(1, &m_meterRboId);
            m_meterRboId = 0;
        }

        // generateFbo will attach single-sample depth if requested.
        m_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    }
}

// Delete all GL objects associated with this framebuffer object
void
RenderTarget::cleanup()
{
    if (m_msaaFboId != 0)
    {
        glDeleteFramebuffers(1, &m_msaaFboId);
        m_msaaFboId = 0;
    }
    if (m_msaaDepthTexId != 0)
    {
        glDeleteTextures(1, &m_msaaDepthTexId);
        m_msaaDepthTexId = 0;
    }

    if (m_colorRboId != 0)
    {
        glDeleteRenderbuffers(1, &m_colorRboId);
        m_colorRboId = 0;
    }

    if (m_depthRboId != 0)
    {
        glDeleteRenderbuffers(1, &m_depthRboId);
        m_depthRboId = 0;
    }
    if (m_meterRboId != 0)
    {
        glDeleteRenderbuffers(1, &m_meterRboId);
        m_meterRboId = 0;
    }
    if (m_meterTexId != 0)
    {
        glDeleteTextures(1, &m_meterTexId);
        m_meterTexId = 0;
    }

    if (m_fboId != 0)
    {
        glDeleteFramebuffers(1, &m_fboId);
        m_fboId = 0;
    }

    if (m_colorTexId != 0)
    {
        glDeleteTextures(1, &m_colorTexId);
        m_colorTexId = 0;
    }

    if (m_depthTexId != 0)
    {
        glDeleteTextures(1, &m_depthTexId);
        m_depthTexId = 0;
    }
}

bool
RenderTarget::resolve(Attachment attachments)
{
    // No explicit resolve needed for non-MSAA FBOs (m_msaaFboId == 0, m_samples == 1).
    if (m_msaaFboId == 0)
        return true;

    // Older shader packs may need a resolved copy even with a multisample depth texture.
    if (m_msaaDepthTexId != 0 && m_depthTexId == 0 && celestia::util::is_set(attachments, Attachment::Depth))
    {
        GLint oldTexture, oldDrawFbo;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTexture);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDrawFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fboId);
        GLenum status = attachDepthTexture(true);
        glBindTexture(GL_TEXTURE_2D, oldTexture);
        if (status != GL_FRAMEBUFFER_COMPLETE)
        {
            celestia::util::GetLogger()->error("Unable to allocate resolved MSAA depth texture (status {:#x}).\n", status);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDrawFbo);
            glDeleteTextures(1, &m_depthTexId);
            m_depthTexId = 0;
            return false;
        }
    }

    // glBlitFramebuffer is affected by the scissor test, but the caller's scissor
    // is in window coordinates while the blit destination is FBO-local. For views
    // that don't start at (0,0) the scissor box wouldn't overlap the destination
    // and the resolve would silently produce nothing. Disable scissor around the
    // blit and restore the GL state afterwards.
    GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissorEnabled)
        glDisable(GL_SCISSOR_TEST);

    // Desktop GL / GLES3: resolve the requested MSAA attachments into their textures.
    // GL_READ_FRAMEBUFFER / GL_DRAW_FRAMEBUFFER and glBlitFramebuffer are available on
    // desktop GL (via ARB_framebuffer_object, which is required) and GLES 3.0+.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_msaaFboId);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fboId);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    constexpr GLenum colorBuffer = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &colorBuffer);
    GLbitfield mask = 0;
    if (celestia::util::is_set(attachments, Attachment::Color))
        mask |= GL_COLOR_BUFFER_BIT;
    if (celestia::util::is_set(attachments, Attachment::Depth))
        mask |= GL_DEPTH_BUFFER_BIT;
    glBlitFramebuffer(0, 0, static_cast<GLint>(m_width), static_cast<GLint>(m_height),
                      0, 0, static_cast<GLint>(m_width), static_cast<GLint>(m_height),
                      mask, GL_NEAREST);
    if (m_meterTexId != 0)
    {
        if (celestia::util::is_set(attachments, Attachment::Meter))
        {
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            // GLES requires draw-buffer indices to match attachment indices.
            constexpr std::array<GLenum, 2> meterBuffers{ GL_NONE, GL_COLOR_ATTACHMENT1 };
            glDrawBuffers(meterBuffers.size(), meterBuffers.data());
            glBlitFramebuffer(0, 0, static_cast<GLint>(m_width), static_cast<GLint>(m_height),
                              0, 0, static_cast<GLint>(m_width), static_cast<GLint>(m_height),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        constexpr std::array<GLenum, 2> buffers{ GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
        glDrawBuffers(buffers.size(), buffers.data());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }

    // Keep multisample depth textures alive for direct sampling in the display pass.
    std::array<GLenum, 3> msaaAttachments{};
    GLsizei count = 0;
    if (m_colorRboId != 0 && celestia::util::is_set(attachments, Attachment::Color))
        msaaAttachments[count++] = GL_COLOR_ATTACHMENT0;
    if (m_depthRboId != 0 && celestia::util::is_set(attachments, Attachment::Depth))
        msaaAttachments[count++] = GL_DEPTH_ATTACHMENT;
    if (m_meterRboId != 0 && celestia::util::is_set(attachments, Attachment::Meter))
        msaaAttachments[count++] = GL_COLOR_ATTACHMENT1;
    invalidateAttachments(GL_READ_FRAMEBUFFER, count, msaaAttachments.data());

    if (scissorEnabled)
        glEnable(GL_SCISSOR_TEST);
    return true;
}

} // namespace celestia::gl
