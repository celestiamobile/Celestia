// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <OpenGL/OpenGL.h>
#include <celengine/glsupport.h>
#include <doctest.h>

class OffscreenGLContext
{
public:
    OffscreenGLContext()
    {
        CGLPixelFormatAttribute attributes[]{ kCGLPFAOpenGLProfile,
                                              static_cast<CGLPixelFormatAttribute>(
                                                  kCGLOGLPVersion_3_2_Core),
                                              static_cast<CGLPixelFormatAttribute>(0) };
        CGLPixelFormatObj       format;
        GLint                   count;
        REQUIRE(CGLChoosePixelFormat(attributes, &format, &count) == kCGLNoError);
        REQUIRE(CGLCreateContext(format, nullptr, &context) == kCGLNoError);
        CGLDestroyPixelFormat(format);
        REQUIRE(CGLSetCurrentContext(context) == kCGLNoError);
        REQUIRE(celestia::gl::init());
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glGenTextures(1, &color);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT, nullptr);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glViewport(0, 0, 1, 1);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_FRAMEBUFFER_SRGB);
        celestia::gl::sRGBRendering = true;
    }

    ~OffscreenGLContext()
    {
        glDeleteTextures(1, &color);
        glDeleteFramebuffers(1, &framebuffer);
        celestia::gl::sRGBRendering = savedLinear;
        CGLSetCurrentContext(nullptr);
        CGLDestroyContext(context);
    }

private:
    bool          savedLinear{ celestia::gl::sRGBRendering };
    CGLContextObj context{};
    GLuint        framebuffer{}, color{};
};
