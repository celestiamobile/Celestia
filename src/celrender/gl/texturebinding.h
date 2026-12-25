// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celengine/glsupport.h>
#include <celrender/texturebinding.h>

namespace celestia::gl
{

inline void selectTextureSlot(gpu::TextureSlot slot)
{
    if (slot.specified())
        glActiveTexture(GL_TEXTURE0 + slot.index());
}

inline void bindTexture(gpu::TextureSlot slot, GLenum target, GLuint texture)
{
    selectTextureSlot(slot);
    glBindTexture(target, texture);
}

} // namespace celestia::gl
