// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "vertexarray.h"
#include "device.h"

#include "binder.h"
#include "buffer.h"

namespace celestia::gl
{

using gpu::VertexObject;

VertexObject
Device::createVertexObject(VertexObject::Primitive primitive)
{
    return VertexObject(primitive, std::make_unique<VertexArray>());
}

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

VertexArray::VertexArray()
{
    glGenVertexArrays(1, &id);
}

VertexArray::~VertexArray()
{
    glDeleteVertexArrays(1, &id);
}

void
VertexArray::bind(std::size_t firstInstance)
{
    auto& binder = Binder::get().bindVAO(id);
    if (!dirty && instanceBase == firstInstance)
        return;

    for (const auto& attr : attributes)
    {
        if (!dirty && !attr.perInstance)
            continue;
        binder.bind(*attr.buffer);
        auto [type, bytes] = format(attr.type);
        auto offset = attr.offset;
        // GLES and WebGL lack base-instance draws. Shift only the instance streams.
        if (attr.perInstance)
            offset += firstInstance * (attr.stride == 0 ? bytes * attr.components : attr.stride);
        glVertexAttribPointer(attr.location, attr.components, type, attr.normalized, attr.stride,
                              reinterpret_cast<const void*>(offset));
        if (dirty)
        {
            glEnableVertexAttribArray(attr.location);
            glVertexAttribDivisor(attr.location, attr.perInstance ? 1 : 0);
        }
    }
    if (dirty && indices)
        binder.bind(*indices);
    instanceBase = firstInstance;
    dirty = false;
}

bool
VertexArray::draw(const VertexObject::Draw& args)
{
    if (dirty)
    {
        for (const auto& attr : attributes)
            if (dynamic_cast<const Buffer*>(attr.buffer.get()) == nullptr)
                return false;
        if (indices && dynamic_cast<const Buffer*>(indices.get()) == nullptr)
            return false;
    }
    bind(args.firstInstance);
    auto mode = primitiveMode(args.primitive);
    if (indices)
    {
        bool narrow = indexType == VertexObject::IndexType::UnsignedShort;
        GLenum type = narrow ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
        auto offset = indexOffset + args.first * (narrow ? sizeof(GLushort) : sizeof(GLuint));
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

    Binder::get().bindVAO(0);
    return true;
}

} // namespace celestia::gl
