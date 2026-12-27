// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <celengine/glsupport.h>
#include <celutil/classops.h>

namespace celestia::gl
{

void setTextureParameter(GLenum target, GLenum name, GLint value);

// Script draws temporarily override the engine's bindings and cached blend state.
class ScopedScriptDraw : private util::NoMove
{
public:
    ScopedScriptDraw(GLuint colorIndex, bool blend, GLenum source, GLenum destination);
    ~ScopedScriptDraw();

private:
    GLuint m_colorIndex;
    std::array<GLfloat, 4> m_color;
    GLint m_vao, m_vbo, m_program;
    GLint m_srcRGB, m_dstRGB, m_srcAlpha, m_dstAlpha;
    bool m_pointSizeEnabled;
    bool m_blendEnabled;
    bool m_scriptBlend;
};

} // namespace celestia::gl
