// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "eclipsetexture.h"

#include "eclipse.h"
#include "glsupport.h"

namespace celestia::engine
{
EclipseTexture::~EclipseTexture()
{
    if (m_id)
        glDeleteTextures(1, &m_id);
}

void EclipseTexture::bind(std::span<const Row> rows)
{
    GLint active;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glActiveTexture(GL_TEXTURE0 + EclipseTextureUnit);
    if (!m_id)
    {
        glGenTextures(1, &m_id);
        glBindTexture(GL_TEXTURE_2D, m_id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    else
        glBindTexture(GL_TEXTURE_2D, m_id);
    if (m_rows.size() != rows.size())
    {
        m_rows.assign(rows.size(), nullptr);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, EclipseProfileSize, static_cast<GLsizei>(rows.size()),
                     0, GL_RGBA, GL_FLOAT, nullptr);
    }
    for (unsigned int row = 0; row < rows.size(); ++row)
    {
        if (!rows[row] || m_rows[row] == rows[row])
            continue;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, row, EclipseProfileSize, 1,
                        GL_RGBA, GL_FLOAT, rows[row]->pixels.data());
        m_rows[row] = rows[row];
    }
    glActiveTexture(active);
}
} // namespace celestia::engine
