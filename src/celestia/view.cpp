// view.cpp
//
// Copyright (C) 2001-2019, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "view.h"

#include <cmath>

#include <celengine/autoexposure.h>
#include <celengine/bloom.h>
#include <celengine/overlay.h>
#include <celengine/rectangle.h>
#include <celengine/shadermanager.h>
#include <celengine/viewporteffect.h>
#include <celrender/device.h>
#include <celutil/logger.h>

using celestia::util::GetLogger;

namespace celestia
{

View::View(View::Type type,
           Observer *observer,
           float x, float y,
           float width, float height) :
    type(type),
    observer(observer),
    x(x),
    y(y),
    width(width),
    height(height)
{
}


View::~View() = default;


void
View::mapWindowToView(float wx, float wy, float& vx, float& vy) const
{
    vx = (wx - x) / width;
    vy = (wy + (y + height - 1)) / height;
    vx = (vx - 0.5f) * (width / height);
    vy = 0.5f - vy;
}


void
View::walkTreeResize(View *sibling, int sign)
{
    float ratio;
    float diff;
    switch (parent->type)
    {
    case View::HorizontalSplit:
        ratio = parent->height / (parent->height -  height);
        sibling->height *= ratio;
        diff = sign == 1 ? parent->y : y + height;
        sibling->y = parent->y + (sibling->y - diff) * ratio;
        break;

    case View::VerticalSplit:
        ratio = parent->width / (parent->width - width);
        sibling->width *= ratio;
        diff = sign == 1 ? parent->x : x + width;
        sibling->x = parent->x + (sibling->x - diff) * ratio;
        break;
    default:
        break;
    }
    if (sibling->child1 != nullptr)
        walkTreeResize(sibling->child1, sign);
    if (sibling->child2 != nullptr)
        walkTreeResize(sibling->child2, sign);
}


bool
View::walkTreeResizeDelta(View *v, float delta, bool check)
{
    View *p = v;
    int sign = -1;
    float ratio, newSize;

    if (v->child1 != nullptr)
    {
        if (!walkTreeResizeDelta(v->child1, delta, check))
            return false;
    }

    if (v->child2 != nullptr)
    {
        if (!walkTreeResizeDelta(v->child2, delta, check))
            return false;
    }

    while (p != child1 && p != child2 && p->parent != nullptr)
        p = p->parent;

    if (p == child1)
        sign = 1;

    switch (type)
    {
    case View::HorizontalSplit:
        delta = -delta;
        ratio = (p->height  + sign * delta) / p->height;
        newSize = v->height * ratio;
        if (newSize <= .1)
            return false;
        if (check)
            return true;
        v->height = newSize;
        v->y = p->y + (v->y - p->y) * ratio;
        if (sign != 1)
            v->y += delta;
        break;

    case View::VerticalSplit:
        ratio = (p->width + sign * delta) / p->width;
        newSize = v->width * ratio;
        if (newSize <= .1)
            return false;
        if (check)
            return true;
        v->width = newSize;
        v->x = p->x + (v->x - p->x) * ratio;
        if (sign != 1)
            v->x += delta;
        break;
    case View::ViewWindow:
        break;
    }

    return true;
}


Observer*
View::getObserver() const
{
    return observer;
}


bool
View::isSplittable(Type _type) const
{
    // If active view is too small, don't split it.
    return (_type == View::HorizontalSplit && height >= 0.2f) ||
           (_type == View::VerticalSplit && width >= 0.2f);
}


bool
View::isRootView() const
{
    return parent == nullptr;
}


void
View::split(Type _type, Observer *o, float splitPos, View **split, View **view)
{
    float w1 = width;
    float h1 = height;
    float w2 = width;
    float h2 = height;
    float x1 = x;
    float y1 = y;
    if (_type == View::VerticalSplit)
    {
        w1 *= splitPos;
        w2 -= w1;
        x1 += w1;
    }
    else
    {
        h1 *= splitPos;
        h2 -= h1;
        y1 += h1;
    }

    *split = new View(_type, nullptr, x, y, width, height);
    (*split)->parent = parent;
    if (parent != nullptr)
    {
        if (parent->child1 == this)
            parent->child1 = *split;
        else
            parent->child2 = *split;
    }
    (*split)->child1 = this;

    width = w1;
    height = h1;
    parent = *split;

    *view = new View(View::ViewWindow, o, x1, y1, w2, h2);
    (*split)->child2 = *view;
    (*view)->parent = *split;
}


View*
View::remove(View* v)
{
    int sign;
    View *sibling;
    if (v->parent->child1 == v)
    {
        sibling = v->parent->child2;
        sign = -1;
    }
    else
    {
        sibling = v->parent->child1;
        sign = 1;
    }
    sibling->parent = v->parent->parent;
    if (v->parent->parent != nullptr)
    {
        if (v->parent->parent->child1 == v->parent)
            v->parent->parent->child1 = sibling;
        else
            v->parent->parent->child2 = sibling;
    }
    v->walkTreeResize(sibling, sign);
    // Keep the promoted subtree's outer edges exact after scaling its children.
    sibling->x = v->parent->x;
    sibling->y = v->parent->y;
    sibling->width = v->parent->width;
    sibling->height = v->parent->height;
    delete(v->parent);
    delete(v);
    return sibling;
}


void
View::reset()
{
    x = 0.0f;
    y = 0.0f;
    width = 1.0f;
    height = 1.0f;
    parent = nullptr;
    child1 = nullptr;
    child2 = nullptr;
    fbos.clear();
}


void
View::drawBorder(Overlay* overlay, int gWidth, int gHeight, const Color &color, float linewidth) const
{
    celestia::Rect r(x * gWidth, y * gHeight, width * gWidth - 1, height * gHeight - 1);
    r.setColor(color);
    r.setType(celestia::Rect::Type::BorderOnly);
    r.setLineWidth(linewidth);
    overlay->drawRectangle(r);
}


std::array<int, 4>
View::pixelViewport(int outputWidth, int outputHeight) const
{
    if (parent == nullptr)
    {
        const auto left = static_cast<int>(std::lround(x * outputWidth));
        const auto bottom = static_cast<int>(std::lround(y * outputHeight));
        return { left, bottom,
                 static_cast<int>(std::lround((x + width) * outputWidth)) - left,
                 static_cast<int>(std::lround((y + height) * outputHeight)) - bottom };
    }

    // Both sides of a split must round the same divider, even for nested views.
    auto rect = parent->pixelViewport(outputWidth, outputHeight);
    bool vertical = parent->type == VerticalSplit;
    int axis = vertical ? 0 : 1;
    float divider = vertical ? parent->child2->x * outputWidth : parent->child2->y * outputHeight;
    int firstSize = static_cast<int>(std::lround(divider)) - rect[axis];
    if (this == parent->child1)
    {
        rect[axis + 2] = firstSize;
    }
    else
    {
        rect[axis] += firstSize;
        rect[axis + 2] -= firstSize;
    }
    return rect;
}

bool
View::updateFBOs(gpu::Device& device, const std::vector<std::unique_ptr<ViewportEffect>>& effects,
                 unsigned int newWidth, unsigned int newHeight, bool needsComposition, int sceneSamples, int outputSamples)
{
    int count = static_cast<int>(effects.size()) + (needsComposition ? 1 : 0);

    if (static_cast<int>(fbos.size()) != count)
        fbos.resize(count);

    // Walk backwards through the chain: this lets us propagate float-source
    // requirements towards index 0 in a single pass (if any later effect
    // needs a float source, all earlier FBOs must also be float so
    // linear-light precision is preserved end-to-end — a half-float
    // tonemap fed by an unorm8 intermediate would still band).
    bool useFloat = false;
    for (int i = count - 1; i >= 0; i--)
    {
        if (i < static_cast<int>(effects.size()))
            useFloat = useFloat || effects[i]->needsFloatSource();

        int samples = 1;
        if (i == 0)
            samples = sceneSamples;
        else if (i == count - 1)
            samples = outputSamples;

        auto& fbo = fbos[i];
        bool needsMeter = i == 0 && !effects.empty()
                          && celestia::util::is_set(effects[0]->sourceAttachments(),
                                                    FramebufferObject::Attachment::Meter);

        if (fbo
            && fbo->width()            == newWidth
            && fbo->height()           == newHeight
            && fbo->requestedSamples() == samples
            && fbo->useFloatColor()    == useFloat
            && fbo->hasMeter()         == needsMeter
            && fbo->binding().belongsTo(device.targets()))
            continue;

        auto attachments = FramebufferObject::Attachment::Color;
        if (i == 0 || !device.requiresExplicitPasses())
            attachments |= FramebufferObject::Attachment::Depth;
        if (i == 0)
            attachments |= FramebufferObject::Attachment::Stencil;
        if (needsMeter)
            attachments |= FramebufferObject::Attachment::Meter;
        fbo.reset();
        fbo = device.createRenderTarget(newWidth, newHeight, attachments, samples, useFloat);
        if (!fbo)
            return false;
        if (!fbo->isValid())
        {
            GetLogger()->error("Error creating view FBO {}.\n", i);
            fbo = nullptr;
            return false;
        }
    }
    return true;
}


FramebufferObject*
View::getFBO(int index) const
{
    if (index < 0 || index >= static_cast<int>(fbos.size()))
        return nullptr;
    return fbos[index].get();
}

} // end namespace celestia
