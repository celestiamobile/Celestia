// celx_gl.cpp
//
// Copyright (C) 2003-2008, the Celestia Development Team
//
// Lua script extensions for Celestia: OpenGL functions
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#include "celx.h"
#include "celx_internal.h"
#include "celx_object.h"
#include <celengine/glsupport.h>
#include <celengine/overlayrenderer.h>
#include <celestia/celestiacore.h>
#include "glcompat.h"


// ==================== OpenGL ====================

class LuaOverlayClipStack
{
public:
    using Box = std::array<GLint, 4>;

    LuaOverlayClipStack(LuaState&, celestia::engine::OverlayRenderer*);
    ~LuaOverlayClipStack();
    LuaOverlayClipStack(const LuaOverlayClipStack&) = delete;
    LuaOverlayClipStack& operator=(const LuaOverlayClipStack&) = delete;

    static LuaOverlayClipStack* current(const LuaState& state) { return state.m_overlayClipStack; }
    bool push(Box);
    bool pop();

private:
    struct ScissorState
    {
        Box box;
        bool enabled;
    };
    LuaState& owner;
    LuaOverlayClipStack* previous;
    celestia::engine::OverlayRenderer* overlay;
    Box currentBox{};
    std::array<ScissorState, 64> states;
    std::size_t depth{ 0 };
};

LuaOverlayClipStack::LuaOverlayClipStack(LuaState& state, celestia::engine::OverlayRenderer* renderer) :
    owner(state), previous(std::exchange(owner.m_overlayClipStack, this)), overlay(renderer)
{
}

bool LuaOverlayClipStack::push(Box box)
{
    if (depth == states.size())
        return false;

    auto& saved = states[depth++];
    if (overlay)
    {
        auto* pass = overlay->pass();
        if (!pass)
            return true;
        if (depth == 1)
            currentBox = { 0, 0, static_cast<int>(pass->target()->width()), static_cast<int>(pass->target()->height()) };
        saved = { currentBox, true };
    }
    else
    {
        saved.enabled = glIsEnabled(GL_SCISSOR_TEST);
        glGetIntegerv(GL_SCISSOR_BOX, saved.box.data());
    }
    if (saved.enabled)
    {
        for (int axis = 0; axis < 2; ++axis)
        {
            // Endpoints can exceed GLint even when both GL rectangles are valid.
            auto end = std::min(std::int64_t{box[axis]} + box[axis + 2],
                                std::int64_t{saved.box[axis]} + saved.box[axis + 2]);
            box[axis] = std::max(box[axis], saved.box[axis]);
            box[axis + 2] = static_cast<GLint>(std::max<std::int64_t>(0, end - box[axis]));
        }
    }
    else
    {
        glEnable(GL_SCISSOR_TEST);
    }
    if (overlay)
    {
        if (!box[2] || !box[3])
            box = {};
        currentBox = box;
        overlay->pass()->setScissor(box[0], box[1], box[2], box[3]);
    }
    else
    {
        glScissor(box[0], box[1], box[2], box[3]);
    }
    return true;
}

bool LuaOverlayClipStack::pop()
{
    if (depth == 0)
        return false;

    const auto& saved = states[--depth];
    if (overlay)
    {
        if (auto* pass = overlay->pass())
        {
            currentBox = saved.box;
            pass->setScissor(currentBox[0], currentBox[1], currentBox[2], currentBox[3]);
        }
        return true;
    }
    glScissor(saved.box[0], saved.box[1], saved.box[2], saved.box[3]);
    if (saved.enabled)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
    return true;
}

LuaOverlayClipStack::~LuaOverlayClipStack()
{
    owner.m_overlayClipStack = previous;
    if (depth != 0)
    {
        depth = 1;
        pop();
    }
}

int LuaState::callOverlayHook()
{
    auto& core = *getAppCore(getState(), AllErrors);
    auto* overlay = core.getRenderer()->overlayRenderer();
    LuaOverlayClipStack clips(*this, overlay);
    int status = callWithTimeslice(1, 1);
    if (overlay)
        fpcFinishOverlay(core);
    return status;
}

static int gl_PushClip(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(4, 4, "Four arguments expected for gl.PushClip()");
    auto* clips = LuaOverlayClipStack::current(*celx.getLuaStateObject());
    if (clips == nullptr)
        return luaL_error(l, "gl.PushClip() requires a renderoverlay callback");

    LuaOverlayClipStack::Box box;
    for (int i = 0; i < 4; ++i)
    {
        double value = luaL_checknumber(l, i + 1);
        if (i >= 2 && value < 0)
            return luaL_error(l, "gl.PushClip() requires nonnegative dimensions");
        value = std::round(value);
        if (!(value >= std::numeric_limits<GLint>::min() && value <= std::numeric_limits<GLint>::max()))
            return luaL_error(l, "gl.PushClip() coordinate out of range");
        box[i] = static_cast<GLint>(value);
    }
    if (!clips->push(box))
        return luaL_error(l, "gl.PushClip() nesting limit reached");
    return 0;
}

static int gl_PopClip(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(0, 0, "No arguments expected for gl.PopClip()");
    auto* clips = LuaOverlayClipStack::current(*celx.getLuaStateObject());
    if (clips == nullptr || !clips->pop())
        return luaL_error(l, "gl.PopClip() without a matching gl.PushClip()");
    return 0;
}

static int glu_LookAt(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(9, 9, "Nine arguments expected for glu.LookAt()");
    float ix = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Frustum must be a number", 0.0);
    float iy = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Frustum must be a number", 0.0);
    float iz = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.Frustum must be a number", 0.0);
    float cx = (float)celx.safeGetNumber(4, WrongType, "argument 4 to gl.Frustum must be a number", 0.0);
    float cy = (float)celx.safeGetNumber(5, WrongType, "argument 5 to gl.Frustum must be a number", 0.0);
    float cz = (float)celx.safeGetNumber(6, WrongType, "argument 6 to gl.Frustum must be a number", 0.0);
    float ux = (float)celx.safeGetNumber(7, WrongType, "argument 4 to gl.Frustum must be a number", 0.0);
    float uy = (float)celx.safeGetNumber(8, WrongType, "argument 5 to gl.Frustum must be a number", 0.0);
    float uz = (float)celx.safeGetNumber(9, WrongType, "argument 6 to gl.Frustum must be a number", 0.0);
    fpcLookAt(ix, iy, iz, cx, cy, cz, ux, uy, uz);
    return 0;
}

static int gl_Frustum(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(6, 6, "Six arguments expected for gl.Frustum()");
    float ll = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Frustum must be a number", 0.0);
    float r = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Frustum must be a number", 0.0);
    float b = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.Frustum must be a number", 0.0);
    float t = (float)celx.safeGetNumber(4, WrongType, "argument 4 to gl.Frustum must be a number", 0.0);
    float n = (float)celx.safeGetNumber(5, WrongType, "argument 5 to gl.Frustum must be a number", 0.0);
    float f = (float)celx.safeGetNumber(6, WrongType, "argument 6 to gl.Frustum must be a number", 0.0);
    fpcFrustum(ll, r, b, t, n, f);
    return 0;
}

static int gl_Ortho(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(6, 6, "Six arguments expected for gl.Ortho()");
    float ll = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Ortho must be a number", 0.0);
    float r = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Ortho must be a number", 0.0);
    float b = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.Ortho must be a number", 0.0);
    float t = (float)celx.safeGetNumber(4, WrongType, "argument 4 to gl.Ortho must be a number", 0.0);
    float n = (float)celx.safeGetNumber(5, WrongType, "argument 5 to gl.Ortho must be a number", 0.0);
    float f = (float)celx.safeGetNumber(6, WrongType, "argument 6 to gl.Ortho must be a number", 0.0);
    fpcOrtho(ll, r, b, t, n, f);
    return 0;
}

static int glu_Ortho2D(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(4, 4, "Six arguments expected for gl.Ortho2D()");
    float ll = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Ortho must be a number", 0.0);
    float r = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Ortho must be a number", 0.0);
    float b = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.Ortho must be a number", 0.0);
    float t = (float)celx.safeGetNumber(4, WrongType, "argument 4 to gl.Ortho must be a number", 0.0);
    fpcOrtho(ll, r, b, t, -1.0f, 1.0f);
    return 0;
}

static int gl_TexCoord(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Two arguments expected for gl.TexCoord()");
    float x = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.TexCoord must be a number", 0.0);
    float y = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.TexCoord must be a number", 0.0);
    fpcTexCoord2f(x, y);
    return 0;
}

static int gl_TexParameter(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(3, 3, "Three arguments expected for gl.TexParameter()");

    // TODO: Need to ensure that these values are integers, or better yet use
    // names.
    float x = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.TexParameter must be a number", 0.0);
    float y = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.TexParameter must be a number", 0.0);
    float z = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.TexParameter must be a number", 0.0);
    fpcTexParameter(*getAppCore(l, AllErrors), x, y, z);
    return 0;
}

static int gl_Vertex(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Two arguments expected for gl.Vertex()");
    float x = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Vertex must be a number", 0.0);
    float y = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Vertex must be a number", 0.0);
    fpcVertex2f(x, y);
    return 0;
}

static int gl_Color(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(4, 4, "Four arguments expected for gl.Color()");
    float r = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Color must be a number", 0.0);
    float g = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Color must be a number", 0.0);
    float b = (float)celx.safeGetNumber(3, WrongType, "argument 3 to gl.Color must be a number", 0.0);
    float a = (float)celx.safeGetNumber(4, WrongType, "argument 4 to gl.Color must be a number", 0.0);
    fpcColor4f(*getAppCore(l, AllErrors), r, g, b, a);
    return 0;
}

static int gl_LineWidth(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.LineWidth()");
    float n = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.LineWidth must be a number", 1.0);
    fpcLineWidth(*getAppCore(l, AllErrors), n);
    return 0;
}

static int gl_PointSize(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.PointSize()");
    float n = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.PointSize must be a number", 1.0);
    fpcPointSize(n);
    return 0;
}

static int gl_Translate(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Two arguments expected for gl.Translate()");
    float x = (float)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Translate must be a number", 0.0);
    float y = (float)celx.safeGetNumber(2, WrongType, "argument 2 to gl.Translate must be a number", 0.0);
    fpcTranslatef(x, y, 0.0f);
    return 0;
}

static int gl_BlendFunc(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Two arguments expected for gl.BlendFunc()");
    int i = (int)celx.safeGetNumber(1, WrongType, "argument 1 to gl.BlendFunc must be a number", 0.0);
    int j = (int)celx.safeGetNumber(2, WrongType, "argument 2 to gl.BlendFunc must be a number", 0.0);
    fpcBlendFunc(static_cast<GLenum>(i), static_cast<GLenum>(j));
    return 0;
}

static int gl_Begin(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.Begin()");
    int i = (int)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Begin must be a number", 0.0);
    fpcBegin(i);
    return 0;
}

static int gl_End(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(0, 0, "No arguments expected for gl.End()");
    fpcEnd(*getAppCore(l, AllErrors));
    return 0;
}

static int gl_Enable(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.Enable()");
    int i = (int)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Enable must be a number", 0.0);
    fpcEnable(i);
    return 0;
}

static int gl_Disable(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.Disable()");
    int i = (int)celx.safeGetNumber(1, WrongType, "argument 1 to gl.Disable must be a number", 0.0);
    fpcDisable(i);
    return 0;
}

static int gl_MatrixMode(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.MatrixMode()");
    int i = (int) celx.safeGetNumber(1, WrongType, "argument 1 to gl.MatrixMode must be a number", 0.0);
    fpcMatrixMode(i);
    return 0;
}

static int gl_PopMatrix(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(0, 0, "No arguments expected for gl.PopMatrix()");
    fpcPopMatrix();
    return 0;
}

static int gl_LoadIdentity(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(0, 0, "No arguments expected for gl.LoadIdentity()");
    fpcLoadIdentity();
    return 0;
}

static int gl_PushMatrix(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(0, 0, "No arguments expected for gl.PushMatrix()");
    fpcPushMatrix();
    return 0;
}

static int gl_MultMatrix(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "One argument expected for gl.MultMatrix()");
    if (!lua_istable(l, 1))
        return luaL_error(l, "argument 1 to gl.MultMatrix must be a table of 16 numbers");
    std::array<GLfloat, 16> m{};
    for (int i = 1; i <= 16; ++i)
    {
        lua_rawgeti(l, 1, i);
        if (lua_type(l, -1) != LUA_TNUMBER)
        {
            lua_pop(l, 1);
            return luaL_error(l, "gl.MultMatrix requires 16 numeric entries");
        }
        double value = lua_tonumber(l, -1);
        lua_pop(l, 1);
        const GLfloat f = static_cast<GLfloat>(value);
        if (!std::isfinite(value) || !std::isfinite(f))
            return luaL_error(l, "gl.MultMatrix requires finite float32-range numeric entries");
        m[static_cast<std::size_t>(i - 1)] = f;
    }
    fpcMultMatrixf(m.data());
    return 0;
}

void LoadLuaGraphicsLibrary(lua_State* l)
{
    CelxLua celx(l);
    lua_newtable(l);

    celx.registerMethod("Frustum", gl_Frustum);
    celx.registerMethod("Ortho", gl_Ortho);
    celx.registerMethod("Color", gl_Color);
    celx.registerMethod("LineWidth", gl_LineWidth);
    celx.registerMethod("PointSize", gl_PointSize);
    celx.registerMethod("TexCoord", gl_TexCoord);
    celx.registerMethod("TexParameter", gl_TexParameter);
    celx.registerMethod("Vertex", gl_Vertex);
    celx.registerMethod("Translate", gl_Translate);
    celx.registerMethod("BlendFunc", gl_BlendFunc);
    celx.registerMethod("Begin", gl_Begin);
    celx.registerMethod("End", gl_End);
    celx.registerMethod("Enable", gl_Enable);
    celx.registerMethod("Disable", gl_Disable);
    celx.registerMethod("MatrixMode", gl_MatrixMode);
    celx.registerMethod("PopMatrix", gl_PopMatrix);
    celx.registerMethod("LoadIdentity", gl_LoadIdentity);
    celx.registerMethod("PushMatrix", gl_PushMatrix);
    celx.registerMethod("MultMatrix", gl_MultMatrix);
    celx.registerMethod("PushClip", gl_PushClip);
    celx.registerMethod("PopClip", gl_PopClip);

    celx.registerValue("QUADS", GL_QUADS);
    celx.registerValue("LIGHTING", GL_LIGHTING);
    celx.registerValue("POINTS", GL_POINTS);
    celx.registerValue("LINES", GL_LINES);
    celx.registerValue("LINE_LOOP", GL_LINE_LOOP);
    celx.registerValue("POLYGON", GL_POLYGON);
    celx.registerValue("PROJECTION", GL_PROJECTION);
    celx.registerValue("MODELVIEW", GL_MODELVIEW);
    celx.registerValue("BLEND", GL_BLEND);
    celx.registerValue("TEXTURE_2D", GL_TEXTURE_2D);
    celx.registerValue("TEXTURE_MAG_FILTER", GL_TEXTURE_MAG_FILTER);
    celx.registerValue("TEXTURE_MIN_FILTER", GL_TEXTURE_MIN_FILTER);
    celx.registerValue("LINEAR", GL_LINEAR);
    celx.registerValue("NEAREST", GL_NEAREST);
    celx.registerValue("SRC_ALPHA", GL_SRC_ALPHA);
    celx.registerValue("ONE_MINUS_SRC_ALPHA", GL_ONE_MINUS_SRC_ALPHA);
    lua_setglobal(l, "gl");

    lua_newtable(l);
    celx.registerMethod("LookAt", glu_LookAt);
    celx.registerMethod("Ortho2D", glu_Ortho2D);
    lua_setglobal(l, "glu");
}
