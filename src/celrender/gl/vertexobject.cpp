// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "vertexobject.h"
#include "device.h"

#include <utility>

#include "binder.h"

celestia::gpu::VertexObject
celestia::gl::Device::createVertexObject(gpu::VertexObject::Primitive primitive)
{
    return gpu::VertexObject(primitive);
}

namespace celestia::gpu
{
namespace
{
GLenum primitiveMode(VertexObject::Primitive primitive)
{
    using Primitive = VertexObject::Primitive;
    switch (primitive)
    {
    case Primitive::Points:        return GL_POINTS;
    case Primitive::Lines:         return GL_LINES;
    case Primitive::LineStrip:     return GL_LINE_STRIP;
    case Primitive::LineLoop:      return GL_LINE_LOOP;
    case Primitive::Triangles:     return GL_TRIANGLES;
    case Primitive::TriangleStrip: return GL_TRIANGLE_STRIP;
    case Primitive::TriangleFan:   return GL_TRIANGLE_FAN;
    }
    return GL_TRIANGLES;
}

struct Format
{
    GLenum type;
    int bytes;
};

Format format(VertexObject::DataType type)
{
    using Type = VertexObject::DataType;
    switch (type)
    {
    case Type::Byte:          return {GL_BYTE, 1};
    case Type::UnsignedByte:  return {GL_UNSIGNED_BYTE, 1};
    case Type::Short:         return {GL_SHORT, 2};
    case Type::UnsignedShort: return {GL_UNSIGNED_SHORT, 2};
    case Type::Int:           return {GL_INT, 4};
    case Type::UnsignedInt:   return {GL_UNSIGNED_INT, 4};
    case Type::Half:          return {GL_HALF_FLOAT, 2};
    case Type::Float:         return {GL_FLOAT, 4};
    }
    return {GL_FLOAT, 4};
}
}

VertexObject::Impl::Impl()
{
    glGenVertexArrays(1, &id);
}

VertexObject::Impl::~Impl()
{
    glDeleteVertexArrays(1, &id);
}

VertexObject::VertexObject() = default;
VertexObject::VertexObject(Primitive primitive) :
    m_impl(std::make_unique<Impl>()), m_primitive(primitive)
{
}
VertexObject::VertexObject(VertexObject&&) noexcept = default;
VertexObject& VertexObject::operator=(VertexObject&&) noexcept = default;
VertexObject::~VertexObject() = default;

VertexObject::Layout
VertexObject::layout() const
{
    if (!m_impl)
        return { {}, m_primitive, std::nullopt };
    return { m_impl->attributes, m_primitive, m_impl->indices ? std::optional{ m_impl->indexType } : std::nullopt };
}

VertexObject&
VertexObject::addAttribute(Attribute attribute)
{
    if (attribute.buffer->type() == Buffer::Type::Vertex)
    {
        m_impl->attributes.push_back(std::move(attribute));
        m_impl->initialized = false;
    }
    return *this;
}

VertexObject&
VertexObject::setIndexBuffer(const Buffer::SharedPtr& buffer, std::size_t byteOffset, IndexType type)
{
    if (buffer->type() == Buffer::Type::Index)
    {
        m_impl->indices = buffer;
        m_impl->indexType = type;
        m_impl->indexOffset = byteOffset;
        m_impl->initialized = false;
    }
    return *this;
}

void
VertexObject::Impl::bind(std::size_t firstInstance)
{
    auto& binder = gl::Binder::get().bindVAO(id);
    if (initialized && instanceBase == firstInstance)
        return;

    for (const auto& attr : attributes)
    {
        if (initialized && !attr.perInstance)
            continue;
        binder.bind(*attr.buffer);
        auto [type, bytes] = format(attr.type);
        auto offset = attr.offset;
        // GLES and WebGL lack base-instance draws. Shift only the instance streams.
        if (attr.perInstance)
            offset += firstInstance * (attr.stride == 0 ? bytes * attr.components : attr.stride);
        glVertexAttribPointer(attr.location, attr.components, type, attr.normalized, attr.stride,
                              reinterpret_cast<const void*>(offset));
        if (!initialized)
        {
            glEnableVertexAttribArray(attr.location);
            glVertexAttribDivisor(attr.location, attr.perInstance ? 1 : 0);
        }
    }
    if (!initialized && indices)
        binder.bind(*indices);
    instanceBase = firstInstance;
    initialized = true;
}

void
VertexObject::draw(const Draw& args)
{
    if (args.count == 0 || args.instances == 0)
        return;

    m_impl->bind(args.firstInstance);
    auto mode = primitiveMode(args.primitive);
    if (m_impl->indices)
    {
        bool narrow = m_impl->indexType == IndexType::UnsignedShort;
        GLenum type = narrow ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
        auto offset = m_impl->indexOffset + args.first * (narrow ? sizeof(GLushort) : sizeof(GLuint));
        auto ptr = reinterpret_cast<const void*>(offset);
        if (args.instances == 1)
            glDrawElements(mode, args.count, type, ptr);
        else
            glDrawElementsInstanced(mode, args.count, type, ptr, args.instances);
    }
    else if (args.instances == 1)
    {
        glDrawArrays(mode, args.first, args.count);
    }
    else
    {
        glDrawArraysInstanced(mode, args.first, args.count, args.instances);
    }

    gl::Binder::get().bindVAO(0);
}

} // namespace celestia::gpu
