// glcompat.h
//
// Copyright (C) 2020-present, the Celestia Development Team
//
// OpenGL 2.1 compatibility layer for OpenGL ES 2.0
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <array>
#include <cassert>
#include <cstddef>                      // offsetof
#include <cstring>                      // memcpy
#include <memory>
#include <utility>
#include <Eigen/Core>
#include <fmt/format.h>
#include <celengine/glsupport.h>
#include <celengine/shadermanager.h>    // CelestiaGLProgram::*Index
#include <celmath/vecgl.h>              // math::translate
#include <celutil/logger.h>
#include "glcompat.h"
#include "glcompatstate.h"


namespace math = celestia::math;

namespace
{
constexpr int MODELVIEW_STACK_DEPTH = 8;
constexpr int PROJECTION_STACK_DEPTH = 4;
using celestia::scripts::GraphicsState;
using celestia::engine::ScriptGraphics;
GraphicsState defaultState;
thread_local GraphicsState* currentState = &defaultState;

GraphicsState& state() { return *currentState; }

class GLSLProgram
{
public:
    explicit GLSLProgram(GLProgram&& prog) : m_prog(std::move(prog))
    {
        m_MVPMatrix = Mat4ShaderParameter(m_prog.getID(), "MVPMatrix");
        m_PointSize = FloatShaderParameter(m_prog.getID(), "PointSize");
        IntegerShaderParameter(m_prog.getID(), "u_tex") = 0;
    }
    ~GLSLProgram() = default;
    GLSLProgram(const GLSLProgram&) = delete;
    GLSLProgram& operator=(const GLSLProgram&) = delete;
    GLSLProgram(GLSLProgram&&) = default;
    GLSLProgram& operator=(GLSLProgram&&) = default;

    void use()
    {
        m_prog.use();
    }
    void setMVPMatrix(const Eigen::Matrix4f &m)
    {
        m_MVPMatrix = m;
    }
    void setPointSize(float s)
    {
        m_PointSize = s;
    }

private:
    GLProgram m_prog;
    Mat4ShaderParameter m_MVPMatrix;
    FloatShaderParameter m_PointSize;
};

#ifdef GL_ES
constexpr char glsl_version[] = "300 es";
#else
constexpr char glsl_version[] = "330";
#endif

constexpr char kVertexShader[] = R"glsl(#version {}
#define SHADER_COLOR {}
#define SHADER_TEXCOORD {}

#ifdef GL_ES
precision highp float;
#endif

layout(location = 0) in vec2 in_Position;
layout(location = 2) in vec2 in_TexCoord0;
#if SHADER_COLOR
layout(location = 8) in vec4 in_Color;
out vec4 v_color;
#endif
#if SHADER_TEXCOORD
out vec2 v_texCoord;
#endif

//uniform mat4 ModelViewMatrix;
//uniform mat4 ProjectionMatrix;
uniform mat4 MVPMatrix;
uniform float PointSize;

invariant gl_Position;

void main(void)
{{
#if SHADER_COLOR
    v_color = in_Color;
#endif
#if SHADER_TEXCOORD
    v_texCoord = in_TexCoord0;
#endif
    gl_Position = MVPMatrix * vec4(in_Position, 0.0, 1.0);
    gl_PointSize = PointSize;
}}
)glsl";

constexpr char kFragmentShader[] = R"glsl(#version {}
#define SHADER_COLOR {}
#define SHADER_TEXCOORD {}

#ifdef GL_ES
precision highp float;
#endif

#if SHADER_COLOR
in vec4 v_color;
#endif
#if SHADER_TEXCOORD
in vec2 v_texCoord;
uniform sampler2D u_tex;
#endif

out vec4 fragColor;

void main(void)
{{
#if SHADER_TEXCOORD
    fragColor = texture(u_tex, v_texCoord);
#endif
#if SHADER_COLOR
    fragColor = v_color;
#endif
}}
)glsl";

enum ShaderAttributes
{
    SHADER_COLOR    = 0,
    SHADER_TEXCOORD = 1,
    SHADER_COUNT    = 2
};

// GL_POINTS == 0 == GL_NONE, so we can't use GL_NONE as the "no primitive
// active" sentinel — that would silently swallow every POINTS draw. Use an
// out-of-range value instead.
constexpr GLenum kNoPrimitive = ~GLenum(0);

using Vertex = ScriptGraphics::Vertex;

GLProgram BuildProgram(const std::string &vertex, const std::string &fragment)
{
    GLShaderStatus status = GLShaderStatus::OK;
    auto vs = GLVertexShader::create(vertex, status);
    auto fs = GLFragmentShader::create(fragment, status);
    if (!vs.isValid() || !fs.isValid())
        return GLProgram{};

    auto builder = GLProgramBuilder::create(status);
    if (status != GLShaderStatus::OK)
        return GLProgram{};

    builder.attach(std::move(vs));
    builder.attach(std::move(fs));

    if (auto program = builder.link(status); status == GLShaderStatus::OK)
        return program;

    return GLProgram{};
}

GLSLProgram* FindGLProgram(ShaderAttributes attr)
{
    static std::array<GLSLProgram*, SHADER_COUNT> programs;
    if (programs[attr] == nullptr)
    {
        int color = attr == SHADER_COLOR ? 1 : 0;
        int texture = attr == SHADER_TEXCOORD ? 1 : 0;
        std::string vertex = fmt::format(kVertexShader, glsl_version, color, texture);
        std::string fragment = fmt::format(kFragmentShader, glsl_version, color, texture);
        auto glprog = BuildProgram(vertex, fragment);
        if (glprog.isValid())
            programs[attr] = std::make_unique<GLSLProgram>(std::move(glprog)).release();
    }
    return programs[attr];
}


GLuint gVao = 0;        // NOSONAR(cpp:S5421) lazily-created GL object handle
GLuint gVbo = 0;        // NOSONAR(cpp:S5421)

void EnsureBuffers()
{
    if (gVao == 0)
    {
        glGenVertexArrays(1, &gVao);
        glGenBuffers(1, &gVbo);
        glBindVertexArray(gVao);
        glBindBuffer(GL_ARRAY_BUFFER, gVbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(state().vertices), nullptr, GL_DYNAMIC_DRAW);
    }
}

std::optional<ScriptGraphics::Primitive> primitive(GLenum value)
{
    switch (value)
    {
    case GL_POINTS: return ScriptGraphics::Primitive::Points;
    case GL_LINES: return ScriptGraphics::Primitive::Lines;
    case GL_LINE_LOOP: return ScriptGraphics::Primitive::LineLoop;
    case GL_LINE_STRIP: return ScriptGraphics::Primitive::LineStrip;
    case GL_TRIANGLES: return ScriptGraphics::Primitive::Triangles;
    case GL_TRIANGLE_STRIP: return ScriptGraphics::Primitive::TriangleStrip;
    case GL_TRIANGLE_FAN: return ScriptGraphics::Primitive::TriangleFan;
    default: return std::nullopt;
    }
}

std::optional<ScriptGraphics::Blend> blend(GLenum value)
{
    switch (value)
    {
    case GL_ZERO: return ScriptGraphics::Blend::Zero;
    case GL_ONE: return ScriptGraphics::Blend::One;
    case GL_SRC_COLOR: return ScriptGraphics::Blend::SrcColor;
    case GL_ONE_MINUS_SRC_COLOR: return ScriptGraphics::Blend::OneMinusSrcColor;
    case GL_DST_COLOR: return ScriptGraphics::Blend::DstColor;
    case GL_ONE_MINUS_DST_COLOR: return ScriptGraphics::Blend::OneMinusDstColor;
    case GL_SRC_ALPHA: return ScriptGraphics::Blend::SrcAlpha;
    case GL_ONE_MINUS_SRC_ALPHA: return ScriptGraphics::Blend::OneMinusSrcAlpha;
    case GL_DST_ALPHA: return ScriptGraphics::Blend::DstAlpha;
    case GL_ONE_MINUS_DST_ALPHA: return ScriptGraphics::Blend::OneMinusDstAlpha;
    case GL_SRC_ALPHA_SATURATE: return ScriptGraphics::Blend::SrcAlphaSaturate;
    default: return std::nullopt;
    }
}

void resetPrimitive()
{
    state().vertexCounter = 0;
    state().texCoordCounter = 0;
    state().colorCounter = 0;
    state().primitive = kNoPrimitive;
}

void Draw()
{
    if (state().primitive == kNoPrimitive || state().vertexCounter == 0)
    {
        resetPrimitive();
        return; // Do nothing
    }

    bool hasTexCoords       = state().texCoordCounter == state().vertexCounter;
    bool hasColors          = state().colorCounter == state().vertexCounter;
    ShaderAttributes type   = hasTexCoords ? SHADER_TEXCOORD : SHADER_COLOR;
    if (state().backend != nullptr)
    {
        auto mode = primitive(state().primitive);
        auto source = blend(state().blendSrc);
        auto destination = blend(state().blendDst);
        if (mode && source && destination && *destination != ScriptGraphics::Blend::SrcAlphaSaturate)
        {
            ScriptGraphics::Parameters parameters{
                state().projectionStack[state().projectionPosition] * state().modelViewStack[state().modelViewPosition],
                state().color, state().pointSize, state().lineWidth, hasTexCoords, hasColors,
                state().blendEnabled, *source, *destination,
            };
            state().backend->draw(*mode, std::span(state().vertices).first(state().vertexCounter), parameters);
        }
        else
            celestia::util::GetLogger()->error("Invalid Lua graphics primitive or blend function.\n");
        resetPrimitive();
        return;
    }

    // Core profile needs a VAO + a real VBO; client-side arrays are gone.
    GLint prevVao = 0;
    GLint prevVbo = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);

    // Keep the engine's generic color separate from each Lua VM's shadow state.
    std::array<GLfloat, 4> prevGenericColor{};
    glGetVertexAttribfv(CelestiaGLProgram::ColorAttributeIndex,
                        GL_CURRENT_VERTEX_ATTRIB, prevGenericColor.data());
    glVertexAttrib4fv(CelestiaGLProgram::ColorAttributeIndex, state().color.data());
    GLfloat previousLineWidth = 1;
    orig_glGetFloatv(GL_LINE_WIDTH, &previousLineWidth);
    glLineWidth(state().lineWidth);
    GLint prevProgram = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);

    EnsureBuffers();
    glBindVertexArray(gVao);
    glBindBuffer(GL_ARRAY_BUFFER, gVbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(Vertex) * state().vertexCounter, state().vertices.data());

    glEnableVertexAttribArray(CelestiaGLProgram::VertexCoordAttributeIndex);
    glVertexAttribPointer(
        CelestiaGLProgram::VertexCoordAttributeIndex,
        2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
        reinterpret_cast<const void*>(offsetof(Vertex, x))
    );

    if (hasTexCoords)
    {
        glEnableVertexAttribArray(CelestiaGLProgram::TextureCoord0AttributeIndex);
        glVertexAttribPointer(
            CelestiaGLProgram::TextureCoord0AttributeIndex,
            2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
            reinterpret_cast<const void*>(offsetof(Vertex, u))
        );
    }
    else
    {
        glDisableVertexAttribArray(CelestiaGLProgram::TextureCoord0AttributeIndex);
    }

    if (hasColors)
    {
        glEnableVertexAttribArray(CelestiaGLProgram::ColorAttributeIndex);
        glVertexAttribPointer(
            CelestiaGLProgram::ColorAttributeIndex,
            4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
            reinterpret_cast<const void*>(offsetof(Vertex, r))
        );
    }
    else
    {
        glDisableVertexAttribArray(CelestiaGLProgram::ColorAttributeIndex);
    }

    if (auto *prog = FindGLProgram(type); prog != nullptr)
    {
        prog->use();
        prog->setMVPMatrix(state().projectionStack[state().projectionPosition] * state().modelViewStack[state().modelViewPosition]);
        prog->setPointSize(state().pointSize);
#ifndef GL_ES
        // Desktop Core: gl_PointSize is only honored when this is enabled.
        // Use orig_glEnable because glEnable is macro-redirected to fpcEnable.
        GLboolean wasPointSizeEnabled = glIsEnabled(GL_PROGRAM_POINT_SIZE);
        if (!wasPointSizeEnabled)
            orig_glEnable(GL_PROGRAM_POINT_SIZE);
#endif
        // Snapshot real GL blend state, apply Lua-emulator blend state for this
        // draw only, then restore. This keeps the engine's Renderer pipeline
        // state cache in sync with actual GL state across the Lua hook.
        GLboolean prevBlend = glIsEnabled(GL_BLEND);
        GLint prevSrcRGB = 0, prevDstRGB = 0, prevSrcA = 0, prevDstA = 0;
        glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRGB);
        glGetIntegerv(GL_BLEND_DST_RGB, &prevDstRGB);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);
        if (state().blendEnabled && !prevBlend)
            orig_glEnable(GL_BLEND);
        else if (!state().blendEnabled && prevBlend)
            orig_glDisable(GL_BLEND);
        if (state().blendEnabled)
            glBlendFuncSeparate(state().blendSrc, state().blendDst, GL_ZERO, GL_ONE);

        glDrawArrays(state().primitive, 0, state().vertexCounter);

        // Restore blend state exactly as the engine left it.
        if (state().blendEnabled && !prevBlend)
            orig_glDisable(GL_BLEND);
        else if (!state().blendEnabled && prevBlend)
            orig_glEnable(GL_BLEND);
        glBlendFuncSeparate(static_cast<GLenum>(prevSrcRGB),
                                  static_cast<GLenum>(prevDstRGB),
                                  static_cast<GLenum>(prevSrcA),
                                  static_cast<GLenum>(prevDstA));
#ifndef GL_ES
        if (!wasPointSizeEnabled)
            orig_glDisable(GL_PROGRAM_POINT_SIZE);
#endif
    }

    // Restore previous binding so we don't pollute the engine's VAO.
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevVbo));
    glBindVertexArray(static_cast<GLuint>(prevVao));

    // Restore generic color attribute so the engine's HUD/labels don't
    // inherit the last Lua gl.Color value.
    glVertexAttrib4fv(CelestiaGLProgram::ColorAttributeIndex, prevGenericColor.data());
    glLineWidth(previousLineWidth);
    if (prevProgram >= 0)
        glUseProgram(static_cast<GLuint>(prevProgram));

    // reset state
    resetPrimitive();
}

void PushVertex(float x, float y)
{
    if (state().vertexCounter < static_cast<GLsizei>(state().vertices.size()))
    {
        state().vertices[state().vertexCounter].x = x;
        state().vertices[state().vertexCounter].y = y;
        state().vertexCounter++;
    }
}

void PushTexCoord(float u, float v)
{
    if (state().texCoordCounter < static_cast<GLsizei>(state().vertices.size()))
    {
        state().vertices[state().texCoordCounter].u = u;
        state().vertices[state().texCoordCounter].v = v;
        state().texCoordCounter++;
    }
}

void PushColor(float r, float g, float b, float a)
{
    if (state().colorCounter < static_cast<GLsizei>(state().vertices.size()))
    {
        state().vertices[state().colorCounter].r = r;
        state().vertices[state().colorCounter].g = g;
        state().vertices[state().colorCounter].b = b;
        state().vertices[state().colorCounter].a = a;
        state().colorCounter++;
    }
}
} // namespace

namespace celestia::scripts
{

GraphicsState::GraphicsState() :
    matrixMode(GL_MODELVIEW), blendSrc(GL_SRC_ALPHA), blendDst(GL_ONE_MINUS_SRC_ALPHA), primitive(kNoPrimitive)
{
    modelViewStack.fill(Eigen::Matrix4f::Identity());
    projectionStack.fill(Eigen::Matrix4f::Identity());
}

GraphicsScope::GraphicsScope(GraphicsState& value, engine::ScriptGraphics* backend) :
    m_previous(std::exchange(currentState, &value))
{
    value.backend = backend;
    if (backend != nullptr)
    {
        backend->color(value.color);
        backend->clip(value.clip);
    }
}

GraphicsScope::~GraphicsScope()
{
    auto* backend = state().backend;
    currentState = m_previous;
    if (backend != nullptr && backend != state().backend)
        backend->clip(std::nullopt);
    if (state().backend != nullptr)
    {
        state().backend->color(state().color);
        state().backend->clip(state().clip);
    }
}

} // namespace celestia::scripts

void
fpcMatrixMode(int _g_matrixMode) noexcept
{
    state().matrixMode = _g_matrixMode;
}

void
fpcPointSize(float size) noexcept
{
    state().pointSize = size;
}

void
fpcPushMatrix() noexcept
{
    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        if (state().modelViewPosition < MODELVIEW_STACK_DEPTH - 1)
        {
            state().modelViewStack[state().modelViewPosition + 1] = state().modelViewStack[state().modelViewPosition];
            state().modelViewPosition++;
        }
        else
            assert(0 && "Matrix stack overflow");
        break;

    case GL_PROJECTION:
        if (state().projectionPosition < PROJECTION_STACK_DEPTH - 1)
        {
            state().projectionStack[state().projectionPosition + 1] = state().projectionStack[state().projectionPosition];
            state().projectionPosition++;
        }
        else
            assert(0 && "Matrix stack overflow");
        break;

    default:
        assert(0 && "Incorrect matrix g_matrixMode");
    }
}

void
fpcPopMatrix() noexcept
{
    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        if (state().modelViewPosition > 0)
            state().modelViewPosition--;
        else
            assert(0 && "Matrix stack underflow");
        break;

    case GL_PROJECTION:
        if (state().projectionPosition > 0)
            state().projectionPosition--;
        else
            assert(0 && "Matrix stack underflow");
        break;

    default:
        assert(0 && "Incorrect matrix g_matrixMode");
    }
}

void
fpcLoadIdentity() noexcept
{
    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        assert(state().modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (state().modelViewPosition < MODELVIEW_STACK_DEPTH)
            state().modelViewStack[state().modelViewPosition] = Eigen::Matrix4f::Identity();
        break;

    case GL_PROJECTION:
        assert(state().projectionPosition < PROJECTION_STACK_DEPTH);
        if (state().projectionPosition < PROJECTION_STACK_DEPTH)
            state().projectionStack[state().projectionPosition] = Eigen::Matrix4f::Identity();
        break;

    default:
        assert(0 && "Incorrect matrix mode");
    }
}

void
fpcLoadMatrixf(const float *data) noexcept
{
    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        state().modelViewStack[state().modelViewPosition] = Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(data));
        break;
    case GL_PROJECTION:
        state().projectionStack[state().projectionPosition] = Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(data));
        break;
    default:
        assert("Incorrect matrix g_matrixMode");
    }
}

void fpcTranslatef(float x, float y, float z) noexcept
{
    Eigen::Matrix4f result;

    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        assert(state().modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (state().modelViewPosition < MODELVIEW_STACK_DEPTH)
        {
            result = math::translate(state().modelViewStack[state().modelViewPosition], x, y, z);
            state().modelViewStack[state().modelViewPosition] = result;
        }
        break;

    case GL_PROJECTION:
        assert(state().projectionPosition < PROJECTION_STACK_DEPTH);
        if (state().projectionPosition < PROJECTION_STACK_DEPTH)
        {
            result = math::translate(state().projectionStack[state().projectionPosition], x, y, z);
            state().projectionStack[state().projectionPosition] = result;
        }
        break;

    default:
        assert(0 && "Incorrect matrix mode");
    }
}

void fpcMultMatrixf(const float *m) noexcept
{
    Eigen::Matrix4f result;

    switch (state().matrixMode)
    {
    case GL_MODELVIEW:
        assert(state().modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (state().modelViewPosition < MODELVIEW_STACK_DEPTH)
        {
            result = state().modelViewStack[state().modelViewPosition] * Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(m));
            state().modelViewStack[state().modelViewPosition] = result;
        }
        break;

    case GL_PROJECTION:
        assert(state().projectionPosition < PROJECTION_STACK_DEPTH);
        if (state().projectionPosition < PROJECTION_STACK_DEPTH)
        {
            result = state().projectionStack[state().projectionPosition] * Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(m));
            state().projectionStack[state().projectionPosition] = result;
        }
        break;

    default:
        assert(0 && "Incorrect matrix mode");
    }
}

void fpcFrustum(float l, float r, float b, float t, float n, float f) noexcept
{
    Eigen::Matrix4f m;
    float rl = r - l;
    float tb = t - b;
    float fn = f - n;
    m << 2.0f*n/rl,      0.0f,  (r + l)/rl,         0.0f,
              0.0f, 2.0f*n/tb,  (t + b)/tb,         0.0f,
              0.0f,      0.0f, -(f + n)/fn, -2.0f*f*n/fn,
              0.0f,      0.0f,       -1.0f,         0.0f;

    fpcMultMatrixf(m.data());
}

void fpcOrtho(float l, float r, float b, float t, float n, float f) noexcept
{
    Eigen::Matrix4f m;
    float rl = r - l;
    float tb = t - b;
    float fn = f - n;
    m << 2.0f/rl,    0.0f,     0.0f, -(r + l)/rl,
            0.0f, 2.0f/tb,     0.0f, -(t + b)/tb,
            0.0f,    0.0f, -2.0f/fn, -(f + n)/fn,
            0.0f,    0.0f,     0.0f,        1.0f;

    fpcMultMatrixf(m.data());
}

void fpcGetFloatv(GLenum pname, GLfloat *params) noexcept
{
    switch (pname)
    {
    case GL_MODELVIEW_MATRIX:
        memcpy(params, state().modelViewStack[state().modelViewPosition].data(), 16*sizeof(float));
        break;
    case GL_PROJECTION_MATRIX:
        memcpy(params, state().projectionStack[state().projectionPosition].data(), 16*sizeof(float));
        break;
    default:
        if (state().backend == nullptr)
            orig_glGetFloatv(pname, params);
        else
            celestia::util::GetLogger()->error("Unsupported Lua graphics matrix query.\n");
        break;
    }
}

void fpcEnable(GLenum param) noexcept
{
    // Do NOT touch real GL state from the Lua hook. The engine maintains a
    // cached PipelineState that would otherwise get out of sync. We shadow
    // blend state and apply it only inside Draw() with save/restore.
    if (param == GL_BLEND)
        state().blendEnabled = true;
}

void fpcDisable(GLenum param) noexcept
{
    if (param == GL_BLEND)
        state().blendEnabled = false;
}

void fpcBlendFunc(GLenum src, GLenum dst) noexcept
{
    // Shadow only; applied inside Draw() with save/restore so the engine's
    // cached blend func stays consistent across the Lua hook.
    state().blendSrc = src;
    state().blendDst = dst;
}

void fpcBegin(GLenum param) noexcept
{
    if (state().primitive == kNoPrimitive)
        state().primitive = (param == GL_POLYGON || param == GL_QUADS) ? GL_TRIANGLE_FAN : param;
}

void fpcEnd() noexcept
{
    Draw();
}

void fpcColor4f(float r, float g, float b, float a) noexcept
{
    if (state().primitive == kNoPrimitive)
    {
        state().color = { r, g, b, a };
        if (state().backend != nullptr)
            state().backend->color(state().color);
    }
    else
        PushColor(r, g, b, a);
}

void fpcLineWidth(float width) noexcept
{
    state().lineWidth = width;
}

void fpcApplyColor() noexcept
{
    if (state().backend == nullptr)
        glVertexAttrib4fv(CelestiaGLProgram::ColorAttributeIndex, state().color.data());
}

bool fpcTexParameter(GLenum target, GLenum name, GLint value) noexcept
{
    if (state().backend == nullptr)
    {
        glTexParameteri(target, name, value);
        return true;
    }
    return target == GL_TEXTURE_2D && state().backend->textureParameter(name, value);
}

void fpcGetScissor(std::array<int, 4>& box, bool& enabled) noexcept
{
    if (state().backend != nullptr)
    {
        enabled = state().clip.has_value();
        box = state().clip.value_or(std::array<int, 4>{});
    }
    else
    {
        enabled = glIsEnabled(GL_SCISSOR_TEST);
        glGetIntegerv(GL_SCISSOR_BOX, box.data());
    }
}

void fpcSetScissor(const std::array<int, 4>& box, bool enabled) noexcept
{
    if (state().backend != nullptr)
    {
        state().clip = enabled ? ScriptGraphics::Clip(box) : std::nullopt;
        state().backend->clip(state().clip);
    }
    else
    {
        glScissor(box[0], box[1], box[2], box[3]);
        if (enabled)
            orig_glEnable(GL_SCISSOR_TEST);
        else
            orig_glDisable(GL_SCISSOR_TEST);
    }
}

void fpcVertex2f(float x, float y) noexcept
{
    PushVertex(x, y);
}

void fpcTexCoord2f(float x, float y) noexcept
{
    PushTexCoord(x, y);
}

void fpcLookAt(float ix, float iy, float iz, float cx, float cy, float cz, float ux, float uy, float uz) noexcept
{
    Eigen::Vector3f forward(cx - ix, cy - iy, cz - iz);
    forward.normalize();
    Eigen::Vector3f up(ux, uy, uz);
    Eigen::Vector3f side = forward.cross(up).normalized();
    // Recompute up as: up = side x forward
    up = side.cross(forward);

    Eigen::Matrix4f m(Eigen::Matrix4f::Identity());
    m.col(0).head(3) = side;
    m.col(1).head(3) = up;
    m.col(2).head(3) = -forward;

    fpcMultMatrixf(&m(0, 0));
    fpcTranslatef(-ix, -iy, -iz);
}
