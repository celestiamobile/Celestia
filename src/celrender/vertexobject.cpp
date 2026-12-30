// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "vertexobject.h"

#include <utility>

namespace celestia::gpu
{

VertexObject::Layout
VertexObject::layout() const
{
    if (!m_bindings)
        return { {}, m_primitive, std::nullopt, nullptr, 0 };
    const auto& b = *m_bindings;
    return { b.attributes, m_primitive, b.indices ? std::optional{ b.indexType } : std::nullopt,
             b.indices.get(), b.indexOffset };
}

VertexObject&
VertexObject::addAttribute(Attribute attribute)
{
    if (attribute.buffer->type() == Buffer::Type::Vertex)
    {
        m_bindings->attributes.push_back(std::move(attribute));
        m_bindings->dirty = true;
    }
    return *this;
}

VertexObject&
VertexObject::setIndexBuffer(const Buffer::SharedPtr& buffer, std::size_t byteOffset, IndexType type)
{
    if (buffer->type() == Buffer::Type::Index)
    {
        m_bindings->indices = buffer;
        m_bindings->indexType = type;
        m_bindings->indexOffset = byteOffset;
        m_bindings->dirty = true;
    }
    return *this;
}

bool VertexObject::draw(const Draw& args)
{
    return args.count == 0 || args.instances == 0 || (m_bindings && m_bindings->draw(args));
}

} // namespace celestia::gpu
