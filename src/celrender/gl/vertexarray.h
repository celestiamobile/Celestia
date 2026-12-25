// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celengine/glsupport.h>
#include <celrender/vertexobject.h>

namespace celestia::gl
{

class VertexArray final : public gpu::VertexObject::Bindings
{
public:
    VertexArray();
    ~VertexArray() override;
    bool draw(const gpu::VertexObject::Draw&) override;

private:
    void bind(std::size_t firstInstance);

    GLuint id{ 0 };
    std::size_t instanceBase{ 0 };
};

} // namespace celestia::gl
