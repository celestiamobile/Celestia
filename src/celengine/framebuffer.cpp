// frambuffer.cpp
//
// Copyright (C) 2010-2020, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "framebuffer.h"

#include <array>
#include <cassert>

#include <celutil/logger.h>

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

} // namespace

FramebufferObject::FramebufferObject(GLuint width, GLuint height, Attachment attachments, int samples, bool useFloatColor) :
    m_width(width),
    m_height(height),
    m_colorTexId(0),
    m_depthTexId(0),
    m_fboId(0),
    m_samples(samples > 1 ? samples : 1),
    m_requestedSamples(m_samples),
    m_useFloatColor(useFloatColor),
    m_status(GL_FRAMEBUFFER_UNSUPPORTED),
    m_owned(true)
{
    if (attachments != Attachment::None)
    {
        generateFbo(attachments);
    }
}

FramebufferObject::FramebufferObject(GLuint fboId) :
    m_width(0),
    m_height(0),
    m_colorTexId(0),
    m_depthTexId(0),
    m_fboId(fboId),
    m_samples(1),
    m_requestedSamples(1),
    m_useFloatColor(false),
    m_status(GL_FRAMEBUFFER_COMPLETE),
    m_owned(false)
{
}

FramebufferObject FramebufferObject::wrapCurrentBinding()
{
    GLint id;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &id);
    return FramebufferObject(static_cast<GLuint>(id));
}

FramebufferObject::FramebufferObject(FramebufferObject &&other) noexcept:
    m_width(other.m_width),
    m_height(other.m_height),
    m_colorTexId(other.m_colorTexId),
    m_depthTexId(other.m_depthTexId),
    m_meterTexId(other.m_meterTexId),
    m_fboId(other.m_fboId),
    m_msaaFboId(other.m_msaaFboId),
    m_colorRboId(other.m_colorRboId),
    m_depthRboId(other.m_depthRboId),
    m_msaaDepthTexId(other.m_msaaDepthTexId),
    m_meterRboId(other.m_meterRboId),
    m_samples(other.m_samples),
    m_requestedSamples(other.m_requestedSamples),
    m_useFloatColor(other.m_useFloatColor),
    m_status(other.m_status),
    m_owned(other.m_owned)
{
    other.m_owned      = false;
    other.m_fboId      = 0;
    other.m_msaaFboId  = 0;
    other.m_colorRboId = 0;
    other.m_depthRboId = 0;
    other.m_msaaDepthTexId = 0;
    other.m_meterRboId = 0;
    other.m_meterTexId = 0;
    other.m_status     = GL_FRAMEBUFFER_UNSUPPORTED;
}

FramebufferObject& FramebufferObject::operator=(FramebufferObject &&other) noexcept
{
    m_width         = other.m_width;
    m_height        = other.m_height;
    m_colorTexId    = other.m_colorTexId;
    m_depthTexId    = other.m_depthTexId;
    m_meterTexId    = other.m_meterTexId;
    m_fboId         = other.m_fboId;
    m_msaaFboId     = other.m_msaaFboId;
    m_colorRboId    = other.m_colorRboId;
    m_depthRboId    = other.m_depthRboId;
    m_msaaDepthTexId = other.m_msaaDepthTexId;
    m_meterRboId    = other.m_meterRboId;
    m_samples       = other.m_samples;
    m_requestedSamples = other.m_requestedSamples;
    m_useFloatColor = other.m_useFloatColor;
    m_status        = other.m_status;
    m_owned         = other.m_owned;

    other.m_owned      = false;
    other.m_fboId      = 0;
    other.m_msaaFboId  = 0;
    other.m_colorRboId = 0;
    other.m_depthRboId = 0;
    other.m_msaaDepthTexId = 0;
    other.m_meterRboId = 0;
    other.m_meterTexId = 0;
    other.m_status     = GL_FRAMEBUFFER_UNSUPPORTED;
    return *this;
}

FramebufferObject::~FramebufferObject()
{
    cleanup();
}

bool
FramebufferObject::isValid() const
{
    return m_status == GL_FRAMEBUFFER_COMPLETE;
}

GLuint
FramebufferObject::colorTexture() const
{
    assert(m_owned && "colorTexture() called on non-owning FBO wrapper");
    return m_colorTexId;
}

GLuint
FramebufferObject::depthTexture() const
{
    assert(m_owned && "depthTexture() called on non-owning FBO wrapper");
    return m_depthTexId;
}

void
FramebufferObject::generateColorTexture(GLuint &texture)
{
    // Create and bind the texture
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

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
FramebufferObject::attachDepthTexture(bool stencil)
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
    GLint internalFormat = stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24;
    if (hasTextureStorage())
        glTexStorage2D(GL_TEXTURE_2D, 1, internalFormat, m_width, m_height);
    else
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, m_width, m_height, 0,
                     stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT, stencil ? GL_UNSIGNED_INT_24_8 : GL_UNSIGNED_INT, nullptr);

    glBindTexture(GL_TEXTURE_2D, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                           GL_TEXTURE_2D, m_depthTexId, 0);
    return glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
}

void
FramebufferObject::generateFbo(Attachment attachments)
{
    bool useRenderbufferMSAA = m_samples > 1 && celestia::util::is_set(attachments, Attachment::Color);

    // Create the texture-based FBO (resolve target for renderbuffer MSAA,
    // or the sole FBO for non-MSAA paths).
    glGenFramebuffers(1, &m_fboId);
    GLint oldFboId;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFboId);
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
            glBindFramebuffer(GL_FRAMEBUFFER, oldFboId);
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
            glBindFramebuffer(GL_FRAMEBUFFER, oldFboId);
            cleanup();
            return;
        }
    }

    glBindFramebuffer(GL_FRAMEBUFFER, oldFboId);
}

void
FramebufferObject::generateMSAAFbo(Attachment attachments)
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
            storage(GL_TEXTURE_2D_MULTISAMPLE, m_samples, GL_DEPTH24_STENCIL8, m_width, m_height, GL_TRUE);
#else
            glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, m_samples, GL_DEPTH24_STENCIL8,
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
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24,
                                             m_width, m_height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                                      GL_RENDERBUFFER, m_depthRboId);
        }
    }

    m_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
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
FramebufferObject::cleanup()
{
    if (!m_owned)
        return;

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
FramebufferObject::bind()
{
    if (isValid())
    {
        glBindFramebuffer(GL_FRAMEBUFFER, id());
        return true;
    }

    return false;
}

bool
FramebufferObject::unbind(GLint oldfboId)
{
    glBindFramebuffer(GL_FRAMEBUFFER, oldfboId);
    return true;
}

bool
FramebufferObject::resolve(Attachment attachments)
{
    assert(m_owned && "resolve() called on non-owning FBO wrapper");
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
    if (m_colorRboId != 0)
        msaaAttachments[count++] = GL_COLOR_ATTACHMENT0;
    if (m_depthRboId != 0)
        msaaAttachments[count++] = GL_DEPTH_ATTACHMENT;
    if (m_meterRboId != 0)
        msaaAttachments[count++] = GL_COLOR_ATTACHMENT1;
    invalidateAttachments(GL_READ_FRAMEBUFFER, count, msaaAttachments.data());

    if (scissorEnabled)
        glEnable(GL_SCISSOR_TEST);
    return true;
}

void
FramebufferObject::discard(Attachment attachments) const
{
    std::array<GLenum, 4> tokens{};
    GLsizei count = 0;
    if (celestia::util::is_set(attachments, Attachment::Color))
        tokens[count++] = GL_COLOR_ATTACHMENT0;
    if (celestia::util::is_set(attachments, Attachment::Depth))
        tokens[count++] = GL_DEPTH_ATTACHMENT;
    if (celestia::util::is_set(attachments, Attachment::Stencil))
        tokens[count++] = GL_STENCIL_ATTACHMENT;
    if (celestia::util::is_set(attachments, Attachment::Meter))
        tokens[count++] = GL_COLOR_ATTACHMENT1;
    invalidateAttachments(GL_FRAMEBUFFER, count, tokens.data());
}
