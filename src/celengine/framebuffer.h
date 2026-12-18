// framebuffer.h
//
// Copyright (C) 2010-2020, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <celutil/flag.h>
#include "glsupport.h"

class FramebufferObject
{
 public:
    enum class Attachment : unsigned int
    {
        None  = 0,
        Color = 0x1,
        Depth = 0x2,
        Stencil = 0x4, // Request packed depth/stencil on a depth attachment.
        Meter = 0x8,
    };

    FramebufferObject() = delete;
    FramebufferObject(GLuint width, GLuint height, Attachment attachments, int samples = 1, bool useFloatColor = false);
    FramebufferObject(const FramebufferObject&) = delete;
    FramebufferObject(FramebufferObject&&) noexcept;
    FramebufferObject& operator=(const FramebufferObject&) = delete;
    FramebufferObject& operator=(FramebufferObject&&) noexcept;
    ~FramebufferObject();

    // Create a non-owning wrapper around the currently bound GL framebuffer.
    // Only id() and bind() are valid on the resulting object.
    static FramebufferObject wrapCurrentBinding();

    // The framebuffer used by bind(), including the MSAA target when present.
    GLuint id() const
    {
        return (!m_owned || m_msaaFboId == 0) ? m_fboId : m_msaaFboId;
    }

    bool isValid() const;
    GLuint width() const
    {
        return m_width;
    }

    GLuint height() const
    {
        return m_height;
    }

    int samples() const
    {
        return m_samples;
    }

    // Keep the request even if allocation falls back to fewer samples.
    int requestedSamples() const
    {
        return m_requestedSamples;
    }

    bool useFloatColor() const
    {
        return m_useFloatColor;
    }

    GLuint colorTexture() const;
    // With directly sampleable MSAA depth, this is zero until the first depth resolve.
    GLuint depthTexture() const;
    GLuint multisampleDepthTexture() const { return m_msaaDepthTexId; }
    GLuint meterTexture() const { return m_meterTexId; }

    bool bind();
    bool unbind(GLint oldfboId);
    bool resolve(Attachment attachments = Attachment::Color);

    // True for MSAA FBOs whose contents must be resolved before sampling.
    bool isMultisample() const { return m_msaaFboId != 0; }

    // Hint that the listed attachments may be discarded. Acts on the current
    // GL_DRAW_FRAMEBUFFER binding.
    void discard(Attachment attachments) const;

 private:
    explicit FramebufferObject(GLuint fboId); // non-owning wrapper; only id() and bind() are valid

    void generateColorTexture(GLuint &texture);
    GLenum attachDepthTexture(bool stencil);
    void generateFbo(Attachment attachments);
    void generateMSAAFbo(Attachment attachments);
    void cleanup();

 private:
    GLuint m_width;
    GLuint m_height;
    GLuint m_colorTexId;
    GLuint m_depthTexId;
    GLuint m_meterTexId{ 0 };
    GLuint m_fboId;
    GLuint m_msaaFboId{ 0 };
    GLuint m_colorRboId{ 0 };
    GLuint m_depthRboId{ 0 };
    GLuint m_msaaDepthTexId{ 0 };
    GLuint m_meterRboId{ 0 };
    int    m_samples;
    int    m_requestedSamples;
    bool   m_useFloatColor;
    GLenum m_status;
    bool   m_owned;
};

ENUM_CLASS_BITWISE_OPS(FramebufferObject::Attachment)
