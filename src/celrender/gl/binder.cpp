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
#include "texturebinding.h"
#include "pipelinestate.inc"
#include "rasterstate.inc"

namespace celestia::gpu
{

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
    }
    return *this;
}

}
