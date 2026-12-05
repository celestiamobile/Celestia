// overlay.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <cstring>
#include <Eigen/Core>
#include <celmath/geomutil.h>
#include <celutil/color.h>
#include <celttf/truetypefont.h>
#include "overlay.h"
#include "videooverlay.h"
#include "imageoverlay.h"
#include "rectangle.h"
#include "render.h"
#include "textlayout.h"

using namespace std;
using namespace Eigen;
using namespace celestia::engine;
namespace math = celestia::math;

Overlay::Overlay(Renderer& r) :
    layout(make_unique<TextLayout>(r.getScreenDpi())),
    renderer(&r)
{
}

Overlay::Overlay(int screenDpi) : layout(make_unique<TextLayout>(screenDpi)) {}

void Overlay::beginLayout(int screenDpi)
{
    layout->setLayoutDirectionFollowTextAlignment(true);
    layout->setScreenDpi(screenDpi);

    projection = math::Ortho2D(0.0f, (float)windowWidth, 0.0f, (float)windowHeight);
    // ModelView is Identity
}

void Overlay::begin()
{
    beginLayout(renderer->getScreenDpi());
    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = {GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA};
    ps.depthMask = true;
    renderer->setPipelineState(ps);
}

void Overlay::end()
{
}


void Overlay::setWindowSize(int w, int h)
{
    windowWidth = w;
    windowHeight = h;
}

void Overlay::setFont(const std::shared_ptr<TextureFont>& f)
{
    layout->setFont(f);
}

void Overlay::setTextAlignment(TextLayout::HorizontalAlignment halign)
{
    layout->setHorizontalAlignment(halign);
}

void Overlay::beginText()
{
    savePos();
    layout->begin(projection);
}

void Overlay::endText()
{
    layout->end();
    restorePos();
}

void Overlay::print(std::string_view s)
{
    layout->render(s);
}

void Overlay::drawRectangle(const celestia::Rect& r) const
{
    renderer->drawRectangle(r, FisheyeOverrideMode::Disabled, projection);
}

std::unique_ptr<ImageOverlay> Overlay::createImageOverlay(const std::filesystem::path& path) const
{
    return std::make_unique<ImageOverlay>(path, renderer);
}

std::shared_ptr<TextureFont> Overlay::loadFont(const std::filesystem::path& path, std::string& error)
{
    auto font = LoadTextureFont(renderer, path);
    if (font == nullptr)
        error = "Could not load overlay font.";
    else
        error.clear();
    return font;
}

std::unique_ptr<Texture> Overlay::loadTexture(const std::filesystem::path& path, Texture::AddressMode address,
                                             Texture::MipMapMode mipmaps, std::string& error)
{
    auto texture = LoadTextureFromFile(path, address, mipmaps, Texture::LinearColorspace);
    error = texture != nullptr ? "" : "Could not load overlay texture.";
    return texture;
}

#ifdef USE_FFMPEG
std::unique_ptr<VideoOverlay> Overlay::createVideoOverlay(const std::filesystem::path& path) const
{
    return std::make_unique<VideoOverlay>(path, renderer);
}
#endif

void Overlay::flushText() const { layout->flush(); }

void Overlay::setColor(float r, float g, float b, float a)
{
    layout->flush();
    glVertexAttrib4f(CelestiaGLProgram::ColorAttributeIndex, r, g, b, a);
}

void Overlay::setColor(const Color& c)
{
    layout->flush();
    glVertexAttrib4f(CelestiaGLProgram::ColorAttributeIndex,
                     c.red(), c.green(), c.blue(), c.alpha());
}

void Overlay::setColor(const Color& c, float a)
{
    layout->flush();
    glVertexAttrib4f(CelestiaGLProgram::ColorAttributeIndex,
                     c.red(), c.green(), c.blue(), a);
}

void Overlay::moveBy(float dx, float dy)
{
    layout->moveRelative(dx, dy);
}

void Overlay::moveBy(int dx, int dy)
{
    layout->moveRelative(static_cast<float>(dx), static_cast<float>(dy));
}

void Overlay::savePos()
{
    posStack.push_back(layout->getCurrentPosition());
}

void Overlay::restorePos()
{
    if (!posStack.empty())
    {
        auto [x, y] = posStack.back();
        layout->moveAbsolute(x, y);
        posStack.pop_back();
    }
}
