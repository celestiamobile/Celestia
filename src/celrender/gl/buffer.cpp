// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "buffer.h"

#include "binder.h"
#include "device.h"

namespace celestia::gl
{
namespace
{
GLenum usageHint(gpu::Buffer::Usage usage)
{
    switch (usage)
    {
    case gpu::Buffer::Usage::Static:  return GL_STATIC_DRAW;
    case gpu::Buffer::Usage::Dynamic: return GL_DYNAMIC_DRAW;
    case gpu::Buffer::Usage::Stream:  return GL_STREAM_DRAW;
    }
    return GL_STATIC_DRAW;
}
}

Buffer::Buffer(Type type) : gpu::Buffer(type)
{
    glGenBuffers(1, &m_id);
#ifdef __EMSCRIPTEN__
    // WebGL 2 permanently classifies a new buffer by its first binding.
    if (type == Type::Index)
    {
        GLint previous;
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &previous);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_id);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(previous));
    }
#endif
}

Buffer::~Buffer()
{
    if (m_id != 0)
    {
        Binder::get().unbind(*this);
        glDeleteBuffers(1, &m_id);
    }
}

GLenum
Buffer::bindForUpload() const
{
    // Element-array bindings belong to the current VAO, not the upload.
    if (type() == Type::Index)
    {
        glBindBuffer(GL_COPY_WRITE_BUFFER, m_id);
        return GL_COPY_WRITE_BUFFER;
    }

    Binder::get().bind(*this);
    return type() == Type::Uniform ? GL_UNIFORM_BUFFER : GL_ARRAY_BUFFER;
}

std::size_t
Device::uniformBufferOffsetAlignment() const noexcept
{
    GLint alignment;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    return static_cast<std::size_t>(alignment);
}

void
Buffer::allocate(std::size_t size, Usage usage, const void* data)
{
    m_size = static_cast<GLsizeiptr>(size);
    glBufferData(bindForUpload(), m_size, data, usageHint(usage));
}

void
Buffer::setData(std::span<const std::byte> data, Usage usage)
{
    allocate(data.size(), usage, data.data());
    if (m_storage)
    {
        GLint allocated;
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &allocated);
        if (allocated != m_size)
            m_size = 0;
    }
}

void
Buffer::setSubData(std::size_t offset, std::span<const std::byte> data)
{
    glBufferSubData(bindForUpload(), static_cast<GLintptr>(offset),
                    static_cast<GLsizeiptr>(data.size()), data.data());
}

Buffer::SharedPtr
Device::createBuffer(Buffer::Type type)
{
    return Buffer::SharedPtr(new Buffer(type), false);
}

Buffer::SharedPtr
Device::createBuffer(Buffer::Type type, std::size_t size, Buffer::Usage usage)
{
    auto* buffer = new Buffer(type);
    buffer->allocate(size, usage, nullptr);
    return Buffer::SharedPtr(buffer, false);
}

Buffer::SharedPtr
Device::createCheckedBuffer(Buffer::Type type, std::size_t size, Buffer::Usage usage)
{
    auto buffer = createBuffer(type, size, usage);
    const auto target = type == Buffer::Type::Uniform ? GL_UNIFORM_BUFFER
                      : type == Buffer::Type::Index ? GL_COPY_WRITE_BUFFER : GL_ARRAY_BUFFER;
    GLint allocated = 0;
    glGetBufferParameteriv(target, GL_BUFFER_SIZE, &allocated);
    if (allocated < 0 || static_cast<std::size_t>(allocated) != size)
        return {};
    return buffer;
}

} // namespace celestia::gl
