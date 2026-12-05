// Copyright (C) 2009-2010 Chris Laurel <claurel@gmail.com>.
//
// OpenGL output extracted from curveplot.cpp. Distributed under the GNU
// Lesser General Public License version 2 or later, or alternatively the GNU
// General Public License version 2 or later; see curveplot.cpp.

#include "curveplot.h"

#include <celrender/linerenderer.h>
#include "render.h"
#include "shadermanager.h"

using celestia::render::LineRenderer;

namespace
{
constexpr unsigned int VertexBufferCapacity = 4096;
constexpr float OrbitThickness = 1.0f;
const Eigen::Matrix4f ModelViewMatrix(Eigen::Matrix4f::Identity());
}

CurvePlotVertexBuffer::CurvePlotVertexBuffer(const Renderer& _renderer) :
    renderer(&_renderer)
{
}

CurvePlotVertexBuffer::~CurvePlotVertexBuffer() = default;

void
CurvePlotVertexBuffer::setup(const Color& _color)
{
    stripLengths.clear();
    currentStripLength = 0;
    color = _color;

    if (lr == nullptr)
    {
        lr = std::make_unique<LineRenderer>(*renderer,
                                            OrbitThickness,
                                            LineRenderer::PrimType::LineStrip,
                                            LineRenderer::StorageType::Stream,
                                            LineRenderer::VertexFormat::P3F_C4UB);
        lr->setVertexCount(VertexBufferCapacity);
    }
    lr->startUpdate();
}

void
CurvePlotVertexBuffer::finish()
{
    lr->finish();
}

void
CurvePlotVertexBuffer::vertex(const Eigen::Vector4d& v, float opacity)
{
    Eigen::Vector3f pos = v.head(3).cast<float>();
    // Distinct curve samples can round to the same GPU position. A zero-length
    // tangent there also prevents the preceding wide-line segment from drawing.
    if (currentStripLength != 0 && pos == lastPosition)
        return;

    lr->addVertex(pos, {color, color.alpha() * opacity});
    lastPosition = pos;
    ++currentStripLength;
}

void
CurvePlotVertexBuffer::end()
{
    if (currentStripLength > 1)
        stripLengths.push_back(currentStripLength);
    else if (currentStripLength == 1)
        lr->dropLast(); // Abandon line strips that contains only one point
    currentStripLength = 0;
}

void
CurvePlotVertexBuffer::flush()
{
    if (currentStripLength > 1)
        end();

    Matrices m = { &renderer->getCurrentProjectionMatrix(), &ModelViewMatrix };
    unsigned int startIndex = 0;
    lr->prerender(); // this will allocate a new GPU buffer if required
    for (unsigned int lineCount : stripLengths)
    {
        lr->render(m, lineCount, startIndex);
        startIndex += lineCount;
    }
    stripLengths.clear();
    lr->clear();
    currentStripLength = 0;
}
