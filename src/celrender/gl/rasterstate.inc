#include <celrender/rasterstate.h>

namespace celestia::gpu
{
namespace
{

void setEnabled(GLenum capability, bool enabled)
{
    if (enabled)
        glEnable(capability);
    else
        glDisable(capability);
}

} // namespace

void initializeRasterState()
{
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    // Multipass rendering needs equal-depth fragments to pass.
    glDepthFunc(GL_LEQUAL);
}

void setCulling(bool enabled)
{
    setEnabled(GL_CULL_FACE, enabled);
}

bool cullingEnabled()
{
    return glIsEnabled(GL_CULL_FACE);
}

void setCullFace(CullFace face)
{
    glCullFace(face == CullFace::Front ? GL_FRONT : GL_BACK);
}

void setFrontFace(Winding winding)
{
    glFrontFace(winding == Winding::Clockwise ? GL_CW : GL_CCW);
}

void setPolygonMode(PolygonMode mode)
{
#ifndef GL_ES
    switch (mode)
    {
    case PolygonMode::Fill:
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        break;
    case PolygonMode::Line:
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        break;
    case PolygonMode::Point:
        glPolygonMode(GL_FRONT_AND_BACK, GL_POINT);
        break;
    }
#else
    (void) mode;
#endif
}

PolygonMode polygonMode()
{
#ifndef GL_ES
    GLint modes[2];
    glGetIntegerv(GL_POLYGON_MODE, modes);
    if (modes[0] == GL_LINE)
        return PolygonMode::Line;
    if (modes[0] == GL_POINT)
        return PolygonMode::Point;
#endif
    return PolygonMode::Fill;
}

void setDepthBias(float slope, float constant)
{
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(slope, constant);
}

void disableDepthBias()
{
    glDisable(GL_POLYGON_OFFSET_FILL);
}

void setLineWidth(float width)
{
    glLineWidth(width);
}

void setProgramPointSize(bool enabled)
{
#ifndef GL_ES
    setEnabled(GL_PROGRAM_POINT_SIZE, enabled);
#else
    (void) enabled;
#endif
}

void setColorMask(ColorMask mask)
{
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
}

ColorMask colorMask()
{
    GLboolean mask[4];
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    return { mask[0] != 0, mask[1] != 0, mask[2] != 0, mask[3] != 0 };
}

bool scissorEnabled()
{
    return glIsEnabled(GL_SCISSOR_TEST);
}

void setScissorEnabled(bool enabled)
{
    setEnabled(GL_SCISSOR_TEST, enabled);
}

void setDepthTest(bool enabled)
{
    setEnabled(GL_DEPTH_TEST, enabled);
}

void beginStencilWrite(unsigned int bits)
{
    glEnable(GL_STENCIL_TEST);
    glStencilMask(bits);
    constexpr GLint zero = 0;
    glClearBufferiv(GL_STENCIL, 0, &zero);
    glStencilFunc(GL_ALWAYS, static_cast<GLint>(bits), bits);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
}

void testStencil(unsigned int bits)
{
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, static_cast<GLint>(bits), bits);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}

void disableStencil()
{
    glDisable(GL_STENCIL_TEST);
    glStencilMask(~GLuint{0});
    glStencilFunc(GL_ALWAYS, 0, ~GLuint{0});
}

} // namespace celestia::gpu
