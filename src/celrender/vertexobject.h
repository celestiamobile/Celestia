// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <span>

#include "buffer.h"

class Color;

namespace celestia::gl { class Device; }

namespace celestia::gpu
{

class VertexObject
{
public:
    static void setConstant(unsigned int location, float x, float y = 0, float z = 0, float w = 1);
    static void setConstant(unsigned int location, const Color&);

    enum class DataType { Byte, UnsignedByte, Short, UnsignedShort, Int, UnsignedInt, Half, Float };
    enum class IndexType { UnsignedShort, UnsignedInt };
    enum class Primitive { Points, Lines, LineStrip, LineLoop, Triangles, TriangleStrip, TriangleFan };

    struct AttributeFormat
    {
        int location;
        int components;
        DataType type;
        bool normalized;
        int stride;
        std::size_t offset;
        bool perInstance;

        bool operator==(const AttributeFormat&) const = default;
    };

    struct Attribute : AttributeFormat
    {
        Buffer::SharedPtr buffer;
    };

    struct Draw
    {
        Primitive primitive;
        int count;
        int first = 0; // In vertices or indices, not bytes.
        int instances = 1;
        std::size_t firstInstance = 0; // Offset in instance records, not a shader ID bias.
    };

    struct Layout
    {
        std::span<const Attribute> attributes;
        Primitive primitive;
        std::optional<IndexType> indexType;
    };

    // Default construction reserves an empty slot without creating a GPU resource.
    VertexObject();
    VertexObject(VertexObject&&) noexcept;
    VertexObject& operator=(VertexObject&&) noexcept;
    ~VertexObject();

    bool created() const { return m_impl != nullptr; }
    Layout layout() const;
    int count() const { return m_count; }
    VertexObject& setCount(int count)
    {
        m_count = count;
        return *this;
    }

    // Stride and offset are in bytes. Zero stride means tightly packed.
    VertexObject& addAttribute(Attribute);
    VertexObject& addVertexBuffer(const Buffer::SharedPtr& buffer, int location, int components, DataType type,
                                  bool normalized = false, int stride = 0, std::size_t offset = 0)
    {
        return addAttribute({{location, components, type, normalized, stride, offset, false}, buffer});
    }
    VertexObject& addInstanceBuffer(const Buffer::SharedPtr& buffer, int location, int components, DataType type,
                                    bool normalized = false, int stride = 0, std::size_t offset = 0)
    {
        return addAttribute({{location, components, type, normalized, stride, offset, true}, buffer});
    }
    VertexObject& setIndexBuffer(const Buffer::SharedPtr&, std::size_t byteOffset, IndexType);

    void draw(const Draw&);
    void draw() { draw(m_count); }
    void draw(int count, int first = 0) { draw({m_primitive, count, first}); }
    void draw(Primitive primitive, int count, int first = 0) { draw({primitive, count, first}); }
    void drawInstances(int instances) { drawInstances(instances, m_count); }
    void drawInstances(int instances, int count) { draw({m_primitive, count, 0, instances}); }

private:
    friend class gl::Device;
    explicit VertexObject(Primitive);
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    Primitive m_primitive{ Primitive::Triangles };
    int m_count{ 0 };
};

} // namespace celestia::gpu
