#include <celrender/rasterstate.h>
#include <celrender/rendertarget.h>
#include "device.h"

namespace celestia::gl
{

void Device::configureReverseZ(bool enable)
{
    m_reversedDepth = enable && clipControl;
}

void Device::initializeRasterState()
{
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    // Multipass rendering needs equal-depth fragments to pass.
    if (clipControl)
        gpu::setReverseDepth(m_reversedDepth);
    else
        glDepthFunc(GL_LEQUAL);
}

} // namespace celestia::gl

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

#if !defined(GL_ES) && (defined(STIPPLED_LINES) || defined(DEPTH_BUFFER_DEBUG))
bool supportsLegacyRaster()
{
    GLint profile = 0;
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    return (profile & GL_CONTEXT_COMPATIBILITY_PROFILE_BIT) != 0;
}
#endif

} // namespace

void setCulling(bool enabled)
{
    setEnabled(GL_CULL_FACE, enabled);
}

#ifdef STIPPLED_LINES
void setLineStipple(bool enabled)
{
#ifndef GL_ES
    if (!supportsLegacyRaster())
        return;
    if (enabled)
        glLineStipple(3, 0x5555);
    setEnabled(GL_LINE_STIPPLE, enabled);
#endif
}
#endif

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

void setReverseDepth(bool reversed)
{
#ifndef GL_ES
    glClipControl(GL_LOWER_LEFT, reversed ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE);
    glClearDepth(reversed ? 0.0 : 1.0);
#elif defined(GL_EXT_clip_control) && !defined(__EMSCRIPTEN__)
    glClipControlEXT(GL_LOWER_LEFT_EXT, reversed ? GL_ZERO_TO_ONE_EXT : GL_NEGATIVE_ONE_TO_ONE_EXT);
    glClearDepthf(reversed ? 0.0f : 1.0f);
#endif
    glDepthFunc(reversed ? GL_GEQUAL : GL_LEQUAL);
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

bool programPointSizeEnabled()
{
#ifndef GL_ES
    return glIsEnabled(GL_PROGRAM_POINT_SIZE) != 0;
#else
    return true;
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

std::array<int, 4> scissorBox()
{
    std::array<int, 4> box;
    glGetIntegerv(GL_SCISSOR_BOX, box.data());
    return box;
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

#ifdef DEPTH_BUFFER_DEBUG
void showDepthBuffer(const RenderTarget& shadowBuffer, int width, int height)
{
#ifndef GL_ES
    if (!supportsLegacyRaster())
        return;
    setDepthTest(false);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, width, 0, height, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glUseProgram(0);
    glColor4f(1, 1, 1, 1);

    TextureSlot::restoreDefault();
    glEnable(GL_TEXTURE_2D);
    shadowBuffer.bindDepth();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);

    glBegin(GL_QUADS);
    float side = 300.0f;
    glTexCoord2f(0.0f, 0.0f);
    glVertex2f(0.0f, 0.0f);
    glTexCoord2f(1.0f, 0.0f);
    glVertex2f(side, 0.0f);
    glTexCoord2f(1.0f, 1.0f);
    glVertex2f(side, side);
    glTexCoord2f(0.0f, 1.0f);
    glVertex2f(0.0f, side);
    glEnd();

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    TextureSlot(0).clear2D();
    glDisable(GL_TEXTURE_2D);
    setDepthTest(true);
#endif
}
#endif

} // namespace celestia::gpu
