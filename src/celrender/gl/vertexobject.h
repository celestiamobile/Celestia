// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <vector>

#include <celengine/glsupport.h>
#include <celrender/vertexobject.h>

namespace celestia::gpu
{

struct VertexObject::Impl
{
    Impl();
    ~Impl();

    void bind(std::size_t firstInstance);

    GLuint id{ 0 };
    std::vector<Attribute> attributes;
    Buffer::SharedPtr indices;
    IndexType indexType{ IndexType::UnsignedShort };
    std::size_t indexOffset{ 0 };
    std::size_t instanceBase{ 0 };
    bool initialized{ false };
};

} // namespace celestia::gpu
