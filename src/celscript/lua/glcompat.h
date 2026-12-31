// Copyright (C) 2020-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <Eigen/Core>
#include <celengine/glsupport.h>

class CelestiaCore;
class Color;
class Texture;
namespace celestia::gpu { struct Sampler; }

// Legacy Lua tokens missing from GLES headers.
#ifndef GL_PROJECTION
#define GL_PROJECTION 0x1701
#endif
#ifndef GL_MODELVIEW
#define GL_MODELVIEW 0x1700
#endif
#ifndef GL_POLYGON
#define GL_POLYGON 0x0009
#endif
#ifndef GL_QUADS
#define GL_QUADS 0x0007
#endif
#ifndef GL_LIGHTING
#define GL_LIGHTING 0x0B50
#endif

void fpcMatrixMode(int mode) noexcept;
void fpcPushMatrix() noexcept;
void fpcPopMatrix() noexcept;
void fpcLoadIdentity() noexcept;
void fpcTranslatef(float x, float y, float z) noexcept;
void fpcMultMatrixf(const float *m) noexcept;
void fpcFrustum(float l, float r, float b, float t, float n, float f) noexcept;
void fpcOrtho(float l, float r, float b, float t, float n, float f) noexcept;
void fpcLookAt(float ix, float iy, float iz, float cx, float cy, float cz, float ux, float uy, float uz) noexcept;
const Eigen::Matrix4f& fpcProjection() noexcept;
Eigen::Matrix4f fpcDrawProjection(bool zeroToOne) noexcept;
const Eigen::Matrix4f& fpcModelView() noexcept;

void fpcEnable(GLenum param) noexcept;
void fpcDisable(GLenum param) noexcept;
void fpcBlendFunc(GLenum src, GLenum dst) noexcept;
void fpcBindTexture(CelestiaCore&, Texture&, std::shared_ptr<celestia::gpu::Sampler> videoSampler = {});
void fpcTexParameter(CelestiaCore&, GLenum, GLenum, GLenum);
void fpcLineWidth(CelestiaCore&, float);
void fpcPointSize(float size) noexcept;
Color fpcColor(CelestiaCore&);
void fpcColor4f(CelestiaCore&, float r, float g, float b, float a) noexcept;
void fpcBegin(GLenum param) noexcept;
void fpcVertex2f(float x, float y) noexcept;
void fpcTexCoord2f(float x, float y) noexcept;
void fpcEnd(CelestiaCore&) noexcept;
void fpcFinishOverlay(CelestiaCore&);
