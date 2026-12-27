// binder.cpp
//
// Copyright (C) 2023-present, Celestia Development Team.
//
// VAO wrapper.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
#include "binder.h"
#include "buffer.h"
#include "scriptdraw.h"
#include "texturebinding.h"
#include "pipelinestate.inc"
#include "rasterstate.inc"
#include "device.h"
#include <celutil/color.h>

namespace celestia::gl
{

void setTextureParameter(GLenum target, GLenum name, GLint value)
{
    glTexParameteri(target, name, value);
}

ScopedScriptDraw::ScopedScriptDraw(GLuint colorIndex, bool blend, GLenum source, GLenum destination) :
    m_colorIndex(colorIndex),
    m_pointSizeEnabled(gpu::programPointSizeEnabled()),
    m_blendEnabled(glIsEnabled(GL_BLEND)),
    m_scriptBlend(blend)
{
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_vbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetVertexAttribfv(m_colorIndex, GL_CURRENT_VERTEX_ATTRIB, m_color.data());
    if (!m_pointSizeEnabled)
        gpu::setProgramPointSize(true);
    if (m_scriptBlend)
    {
        glGetIntegerv(GL_BLEND_SRC_RGB, &m_srcRGB);
        glGetIntegerv(GL_BLEND_DST_RGB, &m_dstRGB);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &m_srcAlpha);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &m_dstAlpha);
        if (!m_blendEnabled)
            glEnable(GL_BLEND);
        glBlendFuncSeparate(source, destination, GL_ZERO, GL_ONE);
    }
    else if (m_blendEnabled)
    {
        glDisable(GL_BLEND);
    }
}

ScopedScriptDraw::~ScopedScriptDraw()
{
    if (m_scriptBlend)
    {
        glBlendFuncSeparate(m_srcRGB, m_dstRGB, m_srcAlpha, m_dstAlpha);
        if (!m_blendEnabled)
            glDisable(GL_BLEND);
    }
    else if (m_blendEnabled)
    {
        glEnable(GL_BLEND);
    }
    if (!m_pointSizeEnabled)
        gpu::setProgramPointSize(false);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBindVertexArray(m_vao);
    glVertexAttrib4fv(m_colorIndex, m_color.data());
    if (m_program >= 0)
        glUseProgram(m_program);
}

void Device::setVertexConstant(unsigned int location, float x, float y, float z, float w)
{
    glVertexAttrib4f(location, x, y, z, w);
}

void Device::setVertexConstant(unsigned int location, const Color& color)
{
#ifdef GL_ES
    glVertexAttrib4fv(location, color.toVector4().data());
#else
    glVertexAttrib4Nubv(location, color.data());
#endif
}

} // namespace celestia::gl

namespace celestia::gpu
{

TextureSlot TextureSlot::current()
{
    GLint active;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    return active - GL_TEXTURE0;
}

void TextureSlot::select() const
{
    gl::selectTextureSlot(*this);
}

void TextureSlot::restoreDefault()
{
    gl::selectTextureSlot(0);
}

void TextureSlot::clear2D() const
{
    gl::bindTexture(*this, GL_TEXTURE_2D, 0);
}

void TextureSlot::clearMultisample() const
{
    gl::bindTexture(*this, GL_TEXTURE_2D_MULTISAMPLE, 0);
}

void TextureSlot::clampToEdgeS() const
{
    select();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
}

void TextureSlot::clampToTransparentBorderS() const
{
#ifdef GL_ES
    if (!gl::OES_texture_border_clamp)
        return;
#endif
    select();
    constexpr float transparent[4]{};
#ifdef GL_ES
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR_OES, transparent);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER_OES);
#else
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, transparent);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
#endif
}

} // namespace celestia::gpu

namespace celestia::gl
{

Binder&
Binder::get()
{
    static Binder binder;
    return binder;
}

Binder&
Binder::bind(const gpu::Buffer &bo)
{
    return bindVBO(bo.type(), static_cast<const Buffer&>(bo).id());
}

Binder&
Binder::unbind(const gpu::Buffer &bo)
{
    if (bo.type() == gpu::Buffer::Type::Uniform)
        return *this;
    const auto bound = bo.type() == gpu::Buffer::Type::Vertex ? m_boundVbo : m_boundIbo;
    if (bound == static_cast<const Buffer&>(bo).id())
        return unbind(bo.type());
    return *this;
}

Binder &
Binder::unbind(gpu::Buffer::Type target)
{
    return bindVBO(target, 0u);
}

Binder&
Binder::bindVAO(GLuint id)
{
    if (m_boundVao != id)
    {
        glBindVertexArray(id);
        m_boundVao = id;
        m_boundVbo = 0u;
        m_boundIbo = 0u;
    }
    return *this;
}

Binder&
Binder::bindVBO(gpu::Buffer::Type target, GLuint id)
{
    // Raw GL calls can change the binding without updating the tracked IDs.
    switch (target)
    {
    case gpu::Buffer::Type::Vertex:
        glBindBuffer(GL_ARRAY_BUFFER, id);
        m_boundVbo = id;
        break;
    case gpu::Buffer::Type::Index:
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, id);
        m_boundIbo = id;
        break;
    case gpu::Buffer::Type::Uniform:
        glBindBuffer(GL_UNIFORM_BUFFER, id);
        break;
    }
    return *this;
}

}
