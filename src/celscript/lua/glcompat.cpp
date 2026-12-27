// glcompat.cpp
//
// Copyright (C) 2020-present, the Celestia Development Team
//
// OpenGL 2.1 compatibility layer for OpenGL ES 2.0
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>                      // offsetof
#include <map>
#include <memory>
#include <vector>
#include <Eigen/Core>
#include <fmt/format.h>
#include <celengine/glsupport.h>
#include <celengine/overlayrenderer.h>
#include <celengine/texture.h>
#include <celrender/device.h>
#include <celengine/shadermanager.h>    // CelestiaGLProgram::*Index
#include <celmath/vecgl.h>              // math::translate
#include <celrender/rasterstate.h>
#include <celestia/celestiacore.h>
#include "glcompat.h"


namespace math = celestia::math;
namespace gpu = celestia::gpu;

namespace
{
constexpr int MODELVIEW_STACK_DEPTH = 8;
constexpr int PROJECTION_STACK_DEPTH = 4;
std::array<Eigen::Matrix4f, MODELVIEW_STACK_DEPTH> g_modelViewStack =
{
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity()

};
std::array<Eigen::Matrix4f, PROJECTION_STACK_DEPTH> g_projectionStack =
{
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity(),
    Eigen::Matrix4f::Identity()
};

int g_modelViewPosition = 0;
int g_projectionPosition = 0;
int g_matrixMode = GL_MODELVIEW;
float g_pointSize = 1.0f; // NOSONAR(cpp:S5421) immediate-mode state shadow

// Lua-emulator blend state. Tracked in shadows so the engine's actual GL
// blend state (and Renderer::m_pipelineState cache) is never modified outside
// of Draw(), where we save/restore around the draw call.
bool   g_blendEnabled = false;                       // NOSONAR(cpp:S5421)
GLenum g_blendSrc     = GL_SRC_ALPHA;                // NOSONAR(cpp:S5421)
GLenum g_blendDst     = GL_ONE_MINUS_SRC_ALPHA;      // NOSONAR(cpp:S5421)

class GLSLProgram
{
public:
    explicit GLSLProgram(std::unique_ptr<gpu::ShaderProgram> prog) : m_prog(std::move(prog))
    {
        m_MVPMatrix = m_prog->parameter<Eigen::Matrix4f>("MVPMatrix");
        m_PointSize = m_prog->parameter<float>("PointSize");
        m_prog->use();
        m_prog->parameter<int>("u_tex") = 0;
    }
    ~GLSLProgram() = default;
    GLSLProgram(const GLSLProgram&) = delete;
    GLSLProgram& operator=(const GLSLProgram&) = delete;
    GLSLProgram(GLSLProgram&&) = default;
    GLSLProgram& operator=(GLSLProgram&&) = default;

    void use()
    {
        m_prog->use();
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
    std::unique_ptr<gpu::ShaderProgram> m_prog;
    Mat4ShaderParameter m_MVPMatrix;
    FloatShaderParameter m_PointSize;
};

constexpr char kVertexShader[] = R"glsl(#define SHADER_COLOR {}
#define SHADER_TEXCOORD {}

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

constexpr char kFragmentShader[] = R"glsl(#define SHADER_COLOR {}
#define SHADER_TEXCOORD {}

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

GLenum gPrimitive = kNoPrimitive;       // NOSONAR(cpp:S5421) immediate-mode state shadow
GLsizei gVertexCounter = 0;             // NOSONAR(cpp:S5421)
GLsizei gTexCoordCounter = 0;           // NOSONAR(cpp:S5421)
GLsizei gColorCounter = 0;              // NOSONAR(cpp:S5421)

struct Vertex
{
    float x, y, u, v, r, g, b, a;
};

std::array<Vertex, 16> vertices {};

} // namespace

struct LuaDrawResources
{
    static LuaDrawResources& get(CelestiaCore& core)
    {
        if (!core.m_luaDrawResources)
            core.m_luaDrawResources = std::make_shared<LuaDrawResources>();
        return *core.m_luaDrawResources;
    }

    std::array<std::unique_ptr<GLSLProgram>, SHADER_COUNT> programs;
    gpu::Buffer::SharedPtr buffer;
    std::array<gpu::VertexObject, 4> layouts;

    Eigen::Vector4f color{ 1, 1, 1, 1 };
    float lineWidth{ 1 };
    Texture* texture{};
    bool singleLevel{};
    std::shared_ptr<gpu::Sampler> videoSampler;
    gpu::Sampler* sampler{};
    std::map<Texture*, gpu::Sampler> filters;
    std::map<gpu::Sampler, std::unique_ptr<gpu::SamplerState>> samplers;
    std::vector<std::unique_ptr<gpu::RenderPipeline>> pipelines;
    struct Page
    {
        gpu::Buffer::SharedPtr buffer;
        gpu::VertexObject layout;
    };
    std::vector<Page> pages;
};

void fpcBindTexture(CelestiaCore& core, Texture& texture, std::shared_ptr<gpu::Sampler> videoSampler)
{
    if (!core.getRenderer()->device().requiresExplicitPasses())
    {
        texture.bind();
        return;
    }
    auto& resources = LuaDrawResources::get(core);
    resources.videoSampler = std::move(videoSampler);
    resources.texture = &texture;
    resources.singleLevel = false;
    if (resources.videoSampler)
    {
        resources.sampler = resources.videoSampler.get();
    }
    else if (auto* image = dynamic_cast<ImageTexture*>(&texture))
    {
        resources.singleLevel = image->sampler().mipFilter == gpu::Sampler::MipFilter::None;
        resources.sampler = &resources.filters.try_emplace(image, image->sampler()).first->second;
    }
    else
    {
        resources.texture = nullptr;
    }
}

void fpcTexParameter(CelestiaCore& core, GLenum target, GLenum name, GLenum value)
{
    if (!core.getRenderer()->device().requiresExplicitPasses())
    {
        glTexParameteri(target, name, value);
        return;
    }
    using Filter = gpu::Sampler::Filter;
    using Mip = gpu::Sampler::MipFilter;
    auto& resources = LuaDrawResources::get(core);
    if (target != GL_TEXTURE_2D || !resources.texture)
        return;
    auto& sampler = *resources.sampler;
    if (name == GL_TEXTURE_WRAP_S || name == GL_TEXTURE_WRAP_T)
    {
        auto& mode = name == GL_TEXTURE_WRAP_S ? sampler.wrapS : sampler.wrapT;
        switch (value)
        {
        case GL_REPEAT: mode = Texture::Wrap; break;
        case GL_MIRRORED_REPEAT: mode = Texture::Mirror; break;
        case GL_CLAMP_TO_EDGE: mode = Texture::EdgeClamp; break;
        case GL_CLAMP_TO_BORDER: mode = Texture::BorderClamp; break;
        default: break;
        }
    }
    else if (name == GL_TEXTURE_MAX_ANISOTROPY_EXT && value >= 1)
    {
        sampler.anisotropy = std::min(value, 16u);
    }
    else if (name == GL_TEXTURE_MAG_FILTER)
    {
        if (value == GL_LINEAR || value == GL_NEAREST)
            sampler.magFilter = value == GL_LINEAR ? Filter::Linear : Filter::Nearest;
    }
    else if (name == GL_TEXTURE_MIN_FILTER)
    {
        switch (value)
        {
        case GL_LINEAR:
        case GL_NEAREST: sampler.mipFilter = Mip::None; break;
        case GL_LINEAR_MIPMAP_NEAREST:
        case GL_NEAREST_MIPMAP_NEAREST: sampler.mipFilter = Mip::Nearest; break;
        case GL_LINEAR_MIPMAP_LINEAR:
        case GL_NEAREST_MIPMAP_LINEAR: sampler.mipFilter = Mip::Linear; break;
        default: return;
        }
        sampler.minFilter = value == GL_LINEAR || value == GL_LINEAR_MIPMAP_NEAREST || value == GL_LINEAR_MIPMAP_LINEAR
            ? Filter::Linear : Filter::Nearest;
    }
}

void fpcLineWidth(CelestiaCore& core, float width)
{
    if (!core.getRenderer()->device().requiresExplicitPasses())
        glLineWidth(width);
    else if (width > 0)
        LuaDrawResources::get(core).lineWidth = width;
}

Color fpcColor(CelestiaCore& core)
{
    const auto& c = LuaDrawResources::get(core).color;
    return { c.x(), c.y(), c.z(), c.w() };
}

namespace
{
#include "scriptoverlay.inc"

GLSLProgram* FindGLProgram(gpu::Device& device, LuaDrawResources& resources, ShaderAttributes attr)
{
    auto& programs = resources.programs;
    if (programs[attr] == nullptr)
    {
        int color = attr == SHADER_COLOR ? 1 : 0;
        int texture = attr == SHADER_TEXCOORD ? 1 : 0;
        std::string vertex = fmt::format(kVertexShader, color, texture);
        std::string fragment = fmt::format(kFragmentShader, color, texture);
        if (auto glprog = device.createShaderProgram({ vertex, fragment }))
            programs[attr] = std::make_unique<GLSLProgram>(std::move(glprog));
    }
    return programs[attr].get();
}

void Draw(Renderer& renderer, LuaDrawResources& resources)
{
    using Primitive = gpu::VertexObject::Primitive;
    using DataType = gpu::VertexObject::DataType;
    // Indexed by GL_POINTS through GL_TRIANGLE_FAN.
    constexpr std::array primitives{ Primitive::Points, Primitive::Lines, Primitive::LineLoop,
                                     Primitive::LineStrip, Primitive::Triangles,
                                     Primitive::TriangleStrip, Primitive::TriangleFan };
    if (gPrimitive >= primitives.size())
        return;

    bool hasTexCoords       = gTexCoordCounter == gVertexCounter;
    bool hasColors          = gColorCounter == gVertexCounter;
    ShaderAttributes type   = hasTexCoords ? SHADER_TEXCOORD : SHADER_COLOR;
    auto& device = renderer.device();
    if (device.requiresExplicitPasses())
    {
        // Hook initialization can execute before Renderer::init creates the overlay.
        if (auto* overlay = renderer.overlayRenderer())
            DrawOverlay(*overlay, resources, primitives[gPrimitive], hasTexCoords, hasColors);
        return;
    }

    // Core profile needs a VAO + a real VBO; client-side arrays are gone.
    GLint prevVao = 0;
    GLint prevVbo = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevVbo);

    // Save the engine's generic color attribute — celx_gl.cpp::gl_Color
    // calls glVertexAttrib4f on location 8 directly, so without this the
    // engine's HUD (which reads the generic value when its color array is
    // disabled) inherits whatever the last Lua gl.Color set.
    std::array<GLfloat, 4> prevGenericColor{};
    glGetVertexAttribfv(CelestiaGLProgram::ColorAttributeIndex,
                        GL_CURRENT_VERTEX_ATTRIB, prevGenericColor.data());
    GLint prevProgram = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);

    auto& buffer = resources.buffer;
    if (!buffer)
        buffer = device.createBuffer(gpu::Buffer::Type::Vertex, sizeof(vertices), gpu::Buffer::Usage::Dynamic);
    buffer->setSubData(0, std::as_bytes(std::span(vertices).first(gVertexCounter)));
    auto& layout = resources.layouts[(hasColors ? 1 : 0) | (hasTexCoords ? 2 : 0)];
    if (!layout.created())
    {
        layout = device.createVertexObject(primitives[gPrimitive]);
        layout.addVertexBuffer(buffer, CelestiaGLProgram::VertexCoordAttributeIndex, 2,
                               DataType::Float, false, sizeof(Vertex), offsetof(Vertex, x));
        if (hasTexCoords)
            layout.addVertexBuffer(buffer, CelestiaGLProgram::TextureCoord0AttributeIndex, 2,
                                   DataType::Float, false, sizeof(Vertex), offsetof(Vertex, u));
        if (hasColors)
            layout.addVertexBuffer(buffer, CelestiaGLProgram::ColorAttributeIndex, 4,
                                   DataType::Float, false, sizeof(Vertex), offsetof(Vertex, r));
    }

    if (auto *prog = FindGLProgram(device, resources, type); prog != nullptr)
    {
        prog->use();
        prog->setMVPMatrix(fpcProjection() * fpcModelView());
        prog->setPointSize(g_pointSize);
        bool wasPointSizeEnabled = gpu::programPointSizeEnabled();
        if (!wasPointSizeEnabled)
            gpu::setProgramPointSize(true);
        // Snapshot real GL blend state, apply Lua-emulator blend state for this
        // draw only, then restore. This keeps the engine's Renderer pipeline
        // state cache in sync with actual GL state across the Lua hook.
        GLboolean prevBlend = glIsEnabled(GL_BLEND);
        GLint prevSrcRGB = 0, prevDstRGB = 0, prevSrcA = 0, prevDstA = 0;
        glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRGB);
        glGetIntegerv(GL_BLEND_DST_RGB, &prevDstRGB);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);
        if (g_blendEnabled && !prevBlend)
            glEnable(GL_BLEND);
        else if (!g_blendEnabled && prevBlend)
            glDisable(GL_BLEND);
        if (g_blendEnabled)
            glBlendFuncSeparate(g_blendSrc, g_blendDst, GL_ZERO, GL_ONE);

        layout.draw(primitives[gPrimitive], gVertexCounter);

        // Restore blend state exactly as the engine left it.
        if (g_blendEnabled && !prevBlend)
            glDisable(GL_BLEND);
        else if (!g_blendEnabled && prevBlend)
            glEnable(GL_BLEND);
        glBlendFuncSeparate(static_cast<GLenum>(prevSrcRGB),
                                  static_cast<GLenum>(prevDstRGB),
                                  static_cast<GLenum>(prevSrcA),
                                  static_cast<GLenum>(prevDstA));
        if (!wasPointSizeEnabled)
            gpu::setProgramPointSize(false);
    }

    // Restore previous binding so we don't pollute the engine's VAO.
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevVbo));
    glBindVertexArray(static_cast<GLuint>(prevVao));

    // Restore generic color attribute so the engine's HUD/labels don't
    // inherit the last Lua gl.Color value.
    glVertexAttrib4fv(CelestiaGLProgram::ColorAttributeIndex, prevGenericColor.data());
    if (prevProgram >= 0)
        glUseProgram(static_cast<GLuint>(prevProgram));
}

void PushVertex(float x, float y)
{
    if (gVertexCounter < static_cast<GLsizei>(vertices.size()))
    {
        vertices[gVertexCounter].x = x;
        vertices[gVertexCounter].y = y;
        gVertexCounter++;
    }
}

void PushTexCoord(float u, float v)
{
    if (gTexCoordCounter < static_cast<GLsizei>(vertices.size()))
    {
        vertices[gTexCoordCounter].u = u;
        vertices[gTexCoordCounter].v = v;
        gTexCoordCounter++;
    }
}

void PushColor(float r, float g, float b, float a)
{
    if (gColorCounter < static_cast<GLsizei>(vertices.size()))
    {
        vertices[gColorCounter].r = r;
        vertices[gColorCounter].g = g;
        vertices[gColorCounter].b = b;
        vertices[gColorCounter].a = a;
        gColorCounter++;
    }
}
} // namespace

void
fpcMatrixMode(int _g_matrixMode) noexcept
{
    g_matrixMode = _g_matrixMode;
}

void
fpcPointSize(float size) noexcept
{
    g_pointSize = size;
}

void
fpcPushMatrix() noexcept
{
    switch (g_matrixMode)
    {
    case GL_MODELVIEW:
        if (g_modelViewPosition < MODELVIEW_STACK_DEPTH - 1)
        {
            g_modelViewStack[g_modelViewPosition + 1] = g_modelViewStack[g_modelViewPosition];
            g_modelViewPosition++;
        }
        else
            assert(0 && "Matrix stack overflow");
        break;

    case GL_PROJECTION:
        if (g_projectionPosition < PROJECTION_STACK_DEPTH - 1)
        {
            g_projectionStack[g_projectionPosition + 1] = g_projectionStack[g_projectionPosition];
            g_projectionPosition++;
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
    switch (g_matrixMode)
    {
    case GL_MODELVIEW:
        if (g_modelViewPosition > 0)
            g_modelViewPosition--;
        else
            assert(0 && "Matrix stack underflow");
        break;

    case GL_PROJECTION:
        if (g_projectionPosition > 0)
            g_projectionPosition--;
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
    switch (g_matrixMode)
    {
    case GL_MODELVIEW:
        assert(g_modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (g_modelViewPosition < MODELVIEW_STACK_DEPTH)
            g_modelViewStack[g_modelViewPosition] = Eigen::Matrix4f::Identity();
        break;

    case GL_PROJECTION:
        assert(g_projectionPosition < PROJECTION_STACK_DEPTH);
        if (g_projectionPosition < PROJECTION_STACK_DEPTH)
            g_projectionStack[g_projectionPosition] = Eigen::Matrix4f::Identity();
        break;

    default:
        assert(0 && "Incorrect matrix mode");
    }
}

void fpcTranslatef(float x, float y, float z) noexcept
{
    Eigen::Matrix4f result;

    switch (g_matrixMode)
    {
    case GL_MODELVIEW:
        assert(g_modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (g_modelViewPosition < MODELVIEW_STACK_DEPTH)
        {
            result = math::translate(g_modelViewStack[g_modelViewPosition], x, y, z);
            g_modelViewStack[g_modelViewPosition] = result;
        }
        break;

    case GL_PROJECTION:
        assert(g_projectionPosition < PROJECTION_STACK_DEPTH);
        if (g_projectionPosition < PROJECTION_STACK_DEPTH)
        {
            result = math::translate(g_projectionStack[g_projectionPosition], x, y, z);
            g_projectionStack[g_projectionPosition] = result;
        }
        break;

    default:
        assert(0 && "Incorrect matrix mode");
    }
}

void fpcMultMatrixf(const float *m) noexcept
{
    Eigen::Matrix4f result;

    switch (g_matrixMode)
    {
    case GL_MODELVIEW:
        assert(g_modelViewPosition < MODELVIEW_STACK_DEPTH);
        if (g_modelViewPosition < MODELVIEW_STACK_DEPTH)
        {
            result = g_modelViewStack[g_modelViewPosition] * Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(m));
            g_modelViewStack[g_modelViewPosition] = result;
        }
        break;

    case GL_PROJECTION:
        assert(g_projectionPosition < PROJECTION_STACK_DEPTH);
        if (g_projectionPosition < PROJECTION_STACK_DEPTH)
        {
            result = g_projectionStack[g_projectionPosition] * Eigen::Map<Eigen::Matrix4f>(const_cast<float*>(m));
            g_projectionStack[g_projectionPosition] = result;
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

const Eigen::Matrix4f& fpcProjection() noexcept
{
    return g_projectionStack[g_projectionPosition];
}

const Eigen::Matrix4f& fpcModelView() noexcept
{
    return g_modelViewStack[g_modelViewPosition];
}

void fpcEnable(GLenum param) noexcept
{
    // Do NOT touch real GL state from the Lua hook. The engine maintains a
    // cached PipelineState that would otherwise get out of sync. We shadow
    // blend state and apply it only inside Draw() with save/restore.
    if (param == GL_BLEND)
        g_blendEnabled = true;
}

void fpcDisable(GLenum param) noexcept
{
    if (param == GL_BLEND)
        g_blendEnabled = false;
}

void fpcBlendFunc(GLenum src, GLenum dst) noexcept
{
    // Shadow only; applied inside Draw() with save/restore so the engine's
    // cached blend func stays consistent across the Lua hook.
    g_blendSrc = src;
    g_blendDst = dst;
}

void fpcBegin(GLenum param) noexcept
{
    if (gPrimitive == kNoPrimitive)
        gPrimitive = (param == GL_POLYGON || param == GL_QUADS) ? GL_TRIANGLE_FAN : param;
}

static void ResetPrimitive()
{
    gVertexCounter = gTexCoordCounter = gColorCounter = 0;
    gPrimitive = kNoPrimitive;
}

void fpcEnd(CelestiaCore& core) noexcept
{
    if (gPrimitive != kNoPrimitive && gVertexCounter != 0)
        Draw(*core.getRenderer(), LuaDrawResources::get(core));
    ResetPrimitive();
}

void fpcFinishOverlay(CelestiaCore& core)
{
    // An error can leave an unfinished primitive. Video frames are borrowed
    // only until the overlay manager releases closed handles after the hook.
    ResetPrimitive();
    auto& resources = LuaDrawResources::get(core);
    if (resources.videoSampler)
    {
        resources.texture = nullptr;
        resources.sampler = nullptr;
        resources.videoSampler.reset();
    }
}

void fpcColor4f(CelestiaCore& core, float r, float g, float b, float a) noexcept
{
    if (gPrimitive != kNoPrimitive)
        PushColor(r, g, b, a);
    else if (core.getRenderer()->device().requiresExplicitPasses())
        LuaDrawResources::get(core).color = { r, g, b, a };
    else
        glVertexAttrib4f(CelestiaGLProgram::ColorAttributeIndex, r, g, b, a);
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
