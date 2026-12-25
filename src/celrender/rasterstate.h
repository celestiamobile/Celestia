#pragma once

#include <array>

namespace celestia::gpu
{

enum class Winding { CounterClockwise, Clockwise };
enum class CullFace { Front, Back };
enum class PolygonMode { Fill, Line, Point };
using ColorMask = std::array<bool, 4>;

// Pass and geometry overrides are independent of the per-draw blend/depth cache.
void initializeRasterState();
void setCulling(bool enabled);
bool cullingEnabled();
void setCullFace(CullFace);
void setFrontFace(Winding);
void setPolygonMode(PolygonMode);
PolygonMode polygonMode();
void setDepthBias(float slope, float constant);
void disableDepthBias();
void setLineWidth(float width);
void setProgramPointSize(bool enabled);
void setColorMask(ColorMask);
ColorMask colorMask();

bool scissorEnabled();
void setScissorEnabled(bool enabled);
void setDepthTest(bool enabled);

// Clear and replace only the selected stencil bits, then test them read-only.
void beginStencilWrite(unsigned int bits);
void testStencil(unsigned int bits);
void disableStencil();

} // namespace celestia::gpu
