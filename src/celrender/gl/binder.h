// binder.h
//
// Copyright (C) 2023-present, Celestia Development Team.
//
// VAO wrapper.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <celengine/glsupport.h>

#include <celrender/buffer.h>

namespace celestia::gl
{

class Binder
{
public:
    /**
     * Get a Binder singleton.
     *
     * @return reference to Binder
     */
    static Binder &get();

    /**
     * @brief Bind a Buffer.
     *
     * Bind a Buffer to a target specified by type.
     *
     * @param bo Buffer to bind.
     * @return self
     */
    Binder &bind(const gpu::Buffer &bo);

    /**
     * @brief Unbind the currently bound Buffer.
     *
     * Unbind the currently bound Buffer specified by its type.
     *
     * @param bo a Buffer to unbind.
     * @return self
     */
    Binder &unbind(const gpu::Buffer &bo);

    Binder &bindVAO(GLuint id);

    /**
     * @brief Unbind the currently bound Buffer.
     *
     * @param target a target to unbind.
     * @return self
     */
    Binder &unbind(gpu::Buffer::Type target);

    //! Destructor.
    ~Binder() = default;

    //! Copying is prohibited.
    Binder(const Binder &) = delete;

    //! Moving is prohibited.
    Binder(Binder &&) = delete;

    //! Copying is prohibited.
    Binder &operator=(const Binder &) = delete;

    //! Moving is prohibited.
    Binder &operator=(Binder &&) = delete;

private:
    Binder() = default;

    Binder &bindVBO(gpu::Buffer::Type target, GLuint id);

    GLuint m_boundVbo{ 0 };
    GLuint m_boundIbo{ 0 };
    GLuint m_boundVao{ 0 };
};

}
