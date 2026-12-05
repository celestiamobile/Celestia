// qtpreferencesdialog.h
//
// Copyright (C) 2007-2008, Celestia Development Team
// celestia-developers@lists.sourceforge.net
//
// Preferences dialog for Celestia's Qt front-end. Based on
// kdeglwidget.h by Christophe Teyssier.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <optional>

#include <celengine/glsupport.h>

#ifdef CELESTIA_WEBGPU_QT
#include <QImage>
#include <QWidget>
#else
#include <QOpenGLWidget>
#endif

#include <celestia/celestiacore.h>

class QKeyEvent;
class QMouseEvent;
class QWheelEvent;
class QWidget;

class Renderer;

namespace celestia::qt
{

class DragHandler;
#ifdef CELESTIA_WEBGPU_QT
class WebGpuWidgetRenderer;
using CelestiaRenderWidget = QWidget;
#else
using CelestiaRenderWidget = QOpenGLWidget;
#endif

/**
  *@author Christophe Teyssier
  */

class CelestiaGlWidget : public CelestiaRenderWidget, public CelestiaCore::CursorHandler
{
    Q_OBJECT

public:
    CelestiaGlWidget(QWidget* parent, const char* name, CelestiaCore* core);
    ~CelestiaGlWidget() override;

    void setCursorShape(CelestiaCore::CursorShape) override;
    CelestiaCore::CursorShape getCursorShape() const override;
    bool warpsCursor() const override;
    void setWarpCursor(bool enabled);
    void getRendererInfo(std::map<std::string, std::string>&) const;
#ifdef CELESTIA_WEBGPU_QT
    QImage grabFramebuffer();
#endif

protected:
#ifdef CELESTIA_WEBGPU_QT
    void initializeGL();
    void paintGL();
    void resizeGL(int w, int h);
    void paintEvent(QPaintEvent*) override;
    QPaintEngine* paintEngine() const override;
#else
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int w, int h) override;
#endif
    void mouseMoveEvent(QMouseEvent* m) override;
    void mousePressEvent(QMouseEvent* m) override;
    void mouseReleaseEvent(QMouseEvent* m) override;
    void wheelEvent(QWheelEvent* w) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e ) override;
    bool event(QEvent* event) override;

    QSize sizeHint() const override;

private:
    bool handleSpecialKey(QKeyEvent* e, bool down);
    void endDrag(bool restorePosition);

    CelestiaCore* appCore;
    Renderer* appRenderer;
    int lastX{ 0 };
    int lastY{ 0 };
    bool dragMoved{ false };
    bool requestedWarp{ true };
    std::optional<bool> dragWarpsCursor;
    std::unique_ptr<DragHandler> dragHandler;
    CelestiaCore::CursorShape currentCursor;
#ifdef CELESTIA_WEBGPU_QT
    std::unique_ptr<WebGpuWidgetRenderer> webgpu;
    bool renderFailed{ false };
#endif
};

} // end namespace celestia::qt
