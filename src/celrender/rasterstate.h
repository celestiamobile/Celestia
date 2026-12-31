#pragma once

#include <array>

namespace celestia::gpu
{

enum class Winding { CounterClockwise, Clockwise };
enum class CullFace { Front, Back };
enum class PolygonMode { Fill, Line, Point };
using ColorMask = std::array<bool, 4>;

// Pass and geometry overrides are independent of the per-draw blend/depth cache.
void setCulling(bool enabled);
bool cullingEnabled();
void setCullFace(CullFace);
void setFrontFace(Winding);
void setPolygonMode(PolygonMode);
PolygonMode polygonMode();
void setDepthBias(float slope, float constant);
void setReverseDepth(bool);
void disableDepthBias();
void setLineWidth(float width);
#ifdef STIPPLED_LINES
void setLineStipple(bool);
#endif
#ifdef DEPTH_BUFFER_DEBUG
class RenderTarget;
void showDepthBuffer(const RenderTarget&, int width, int height);
#endif
void setProgramPointSize(bool enabled);
bool programPointSizeEnabled();
void setColorMask(ColorMask);
ColorMask colorMask();

bool scissorEnabled();
std::array<int, 4> scissorBox();
void setScissorEnabled(bool enabled);
void setDepthTest(bool enabled);

// Clear and replace only the selected stencil bits, then test them read-only.
void beginStencilWrite(unsigned int bits);
void testStencil(unsigned int bits);
void disableStencil();

} // namespace celestia::gpu
