// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "warpmesh.h"

#include <cstddef>
#include <limits>
#include <type_traits>

#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include "shadermanager.h"

namespace gl = celestia::gl;

void
WarpMesh::setUpVertexObject(gl::VertexObject& vo) const
{
    static_assert(sizeof(WarpMesh::WarpVertex) == 5 * sizeof(float));
    static_assert(std::is_standard_layout_v<WarpMesh::WarpVertex>);

    const std::uint32_t vertexCount = m_nx * m_ny;
    auto buf = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                                  std::as_bytes(std::span{m_data}),
                                  gl::Buffer::BufferUsage::StaticDraw);

    vo.addVertexBuffer(
        buf,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(WarpMesh::WarpVertex),
        offsetof(WarpMesh::WarpVertex, x));
    vo.addVertexBuffer(
        buf,
        CelestiaGLProgram::TextureCoord0AttributeIndex,
        2,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(WarpMesh::WarpVertex),
        offsetof(WarpMesh::WarpVertex, u));
    vo.addVertexBuffer(
        buf,
        CelestiaGLProgram::IntensityAttributeIndex,
        1,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(WarpMesh::WarpVertex),
        offsetof(WarpMesh::WarpVertex, i));

    auto meshIndices = indices();
    constexpr auto MaxUShortVertices = std::numeric_limits<std::uint16_t>::max() + UINT32_C(1);
    if (vertexCount <= MaxUShortVertices)
    {
        std::vector<GLushort> shortIndices(meshIndices.begin(), meshIndices.end());
        vo.setIndexBuffer(gl::Buffer::create(gl::Buffer::TargetHint::ElementArray,
                                             std::as_bytes(std::span{shortIndices})),
                          0, gl::VertexObject::IndexType::UnsignedShort);
    }
    else
    {
        vo.setIndexBuffer(gl::Buffer::create(gl::Buffer::TargetHint::ElementArray,
                                             std::as_bytes(std::span{meshIndices})),
                          0, gl::VertexObject::IndexType::UnsignedInt);
    }
    vo.setCount(static_cast<GLsizei>(meshIndices.size()));
}
