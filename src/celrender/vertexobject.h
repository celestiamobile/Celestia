// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "buffer.h"

namespace celestia::gpu
{

class VertexObject
{
public:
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
        const Buffer* indexBuffer;
        std::size_t indexOffset;

        std::size_t indexWidth() const
        {
            return indexType == IndexType::UnsignedShort ? sizeof(std::uint16_t) : sizeof(std::uint32_t);
        }

        bool containsIndices(std::size_t bufferSize, std::size_t first, std::size_t count) const
        {
            const auto width = indexWidth();
            if (!indexType || indexOffset > bufferSize || indexOffset % width != 0)
                return false;
            const auto available = (bufferSize - indexOffset) / width;
            return first <= available && count <= available - first;
        }
    };

    // Encoders consume the bindings directly. Immediate backends can extend
    // them with cached native state for legacy draws.
    struct Bindings
    {
        virtual ~Bindings() = default;
        virtual bool draw(const Draw&) { return false; }

        std::vector<Attribute> attributes;
        Buffer::SharedPtr indices;
        IndexType indexType{ IndexType::UnsignedShort };
        std::size_t indexOffset{ 0 };
        bool dirty{ true };
    };

    // Default construction reserves an empty slot without creating a GPU resource.
    VertexObject() = default;
    explicit VertexObject(Primitive primitive, std::unique_ptr<Bindings> bindings = std::make_unique<Bindings>()) :
        m_bindings(std::move(bindings)), m_primitive(primitive)
    {
    }

    bool created() const { return m_bindings != nullptr; }
    Layout layout() const;
    void setPrimitive(Primitive primitive) { m_primitive = primitive; }
    int count() const { return m_count; }
    VertexObject& setCount(int count)
    {
        m_count = count;
        return *this;
    }

    void clearAttributes()
    {
        m_bindings->attributes.clear();
        m_bindings->dirty = true;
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

    bool draw(const Draw&);
    bool draw() { return draw(m_count); }
    bool draw(int count, int first = 0) { return draw({m_primitive, count, first}); }
    bool draw(Primitive primitive, int count, int first = 0) { return draw({primitive, count, first}); }
    bool drawInstances(int instances) { return drawInstances(instances, m_count); }
    bool drawInstances(int instances, int count) { return draw({m_primitive, count, 0, instances}); }

private:
    std::unique_ptr<Bindings> m_bindings;
    Primitive m_primitive{ Primitive::Triangles };
    int m_count{ 0 };
};

} // namespace celestia::gpu
