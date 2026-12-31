// glshader.cpp
//
// Copyright (C) 2001-2006, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "glshader.h"
#include <celengine/glsupport.h>

#include <algorithm>
#include <cassert>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <fmt/ostream.h>

#include <celengine/shadermanager.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/device.h>
#include <celutil/logger.h>

using namespace std::string_view_literals;

using celestia::util::GetLogger;

namespace
{
constexpr std::string_view
shaderType(GLenum shaderType)
{
    switch (shaderType)
    {
    case GL_VERTEX_SHADER:
        return "vertex"sv;
    case GL_FRAGMENT_SHADER:
        return "fragment"sv;
#ifdef GL_COMPUTE_SHADER
    case GL_COMPUTE_SHADER:
        return "compute"sv;
#endif
    default:
        assert(0);
        return std::string_view{};
    }
}

std::string
GetInfoLog(GLuint obj)
{
    bool isShader;
    if (glIsShader(obj))
    {
        isShader = true;
    }
    else if (glIsProgram(obj))
    {
        isShader = false;
    }
    else
    {
        GetLogger()->error("Unknown object passed to GetInfoLog()!\n");
        return std::string();
    }

    GLint logLength;
    if (isShader)
        glGetShaderiv(obj, GL_INFO_LOG_LENGTH, &logLength);
    else
        glGetProgramiv(obj, GL_INFO_LOG_LENGTH, &logLength);

    if (logLength <= 0)
        return std::string();

    std::string infoLog(static_cast<std::string::size_type>(logLength), '\0');

    GLsizei charsWritten;
    if (isShader)
        glGetShaderInfoLog(obj, logLength, &charsWritten, infoLog.data());
    else
        glGetProgramInfoLog(obj, logLength, &charsWritten, infoLog.data());

    if (charsWritten <= 0)
        return std::string();

    infoLog.resize(static_cast<std::string::size_type>(charsWritten));
    return infoLog;
}

template<typename... Args>
void
#if FMT_VERSION < 90000
writeShaderLog(std::string_view format, Args&&... args)
#else
writeShaderLog(fmt::format_string<Args...> format, Args&&... args)
#endif
{
    if (g_shaderLogFile == nullptr)
        return;

    fmt::print(*g_shaderLogFile, format, std::forward<Args>(args)...);
}

void
dumpShaderSource(std::ostream& out, std::string_view source)
{
    std::size_t lineNumber = 1;
    while (!source.empty())
    {
        auto pos = source.find('\n');
        fmt::print(out, "{}: {}\n", lineNumber++, source.substr(0, pos));
        if (pos == std::string_view::npos)
            break;
        source.remove_prefix(pos + 1);
    }
    out.flush();
}

bool
attachShader(GLuint program, GLenum type, std::string_view source)
{
    if (source.empty() || source.size() > std::numeric_limits<GLint>::max())
    {
        writeShaderLog("Invalid {} shader source length: {}\n", shaderType(type), source.size());
        return false;
    }

    GLuint shader = glCreateShader(type);
    if (shader == 0)
    {
        writeShaderLog("Could not obtain {} shader id\n", shaderType(type));
        return false;
    }

    const char* ptr = source.data();
    GLint length = static_cast<GLint>(source.size());
    glShaderSource(shader, 1, &ptr, &length);
    glCompileShader(shader);
    GLint success;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (success == GL_TRUE)
        glAttachShader(program, shader);
    else
        writeShaderLog("Error compiling {} shader:\n{}", shaderType(type), GetInfoLog(shader));

    // Attached stages stay alive until the program releases them.
    glDeleteShader(shader);
    return success == GL_TRUE;
}

class GLProgram final : public celestia::gpu::ShaderProgram
{
public:
    explicit GLProgram(GLuint id) : m_id(id) {}
    ~GLProgram() override { glDeleteProgram(m_id); }
    void use() const override
    {
        glUseProgram(m_id);
        if (m_texturesPending)
        {
            for (auto [location, unit] : m_textures)
                glUniform1i(location, unit);
            m_texturesPending = false;
        }
    }
    void setTextureBinding(celestia::gpu::TextureBinding binding) const override
    {
        assert(binding.slot.specified());
        parameter<int>(binding.name).set(static_cast<int>(binding.slot.index()));
    }
    int attribIndex(const char* name) const override { return glGetAttribLocation(m_id, name); }

    celestia::gl::ProgramBindings bindings() const
    {
        return { m_textureMask, m_volumeMask, m_blocks.size(), m_depthTexture, m_multisampleDepth };
    }

    bool configureTextures(std::span<const TextureSampler> textures, celestia::gpu::TextureBinding depth)
    {
        if (textures.empty() && !depth.slot.specified())
            return true;

        GLint limit, count, maxLength;
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &limit);
        glGetProgramiv(m_id, GL_ACTIVE_UNIFORMS, &count);
        glGetProgramiv(m_id, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxLength);
        std::vector<char> name(maxLength);
        for (GLint i = 0; i < count; ++i)
        {
            GLint size;
            GLenum type;
            glGetActiveUniform(m_id, i, maxLength, nullptr, &size, &type, name.data());
            // Numeric uniforms (including block members) are bound separately.
            if (type == GL_FLOAT || type == GL_INT || type == GL_UNSIGNED_INT
                || (type >= GL_FLOAT_VEC2 && type <= GL_FLOAT_MAT4)
                || (type >= GL_FLOAT_MAT2x3 && type <= GL_FLOAT_MAT4x3)
                || (type >= GL_UNSIGNED_INT_VEC2 && type <= GL_UNSIGNED_INT_VEC4))
                continue;
            // Explicit bindings represent individual textures, not sampler arrays.
            if (size != 1)
                return false;
            if (depth.name && std::string_view(depth.name) == name.data())
            {
                const GLint location = glGetUniformLocation(m_id, depth.name);
                if (location < 0 || depth.slot.index() >= static_cast<unsigned int>(limit)
                    || (type != GL_SAMPLER_2D && type != GL_SAMPLER_2D_MULTISAMPLE))
                    return false;
                m_depthTexture = depth.slot;
                m_multisampleDepth = type == GL_SAMPLER_2D_MULTISAMPLE;
                m_textures.emplace_back(location, static_cast<GLint>(depth.slot.index()));
                continue;
            }
            const auto binding = std::find_if(textures.begin(), textures.end(), [&](const auto& entry)
            {
                return entry.name && std::string_view(entry.name) == name.data();
            });
            if (binding == textures.end() || type != (binding->volume ? GL_SAMPLER_3D : GL_SAMPLER_2D))
                return false;
            const GLint location = glGetUniformLocation(m_id, binding->name);
            if (location < 0)
                return false;
            m_textures.emplace_back(location, static_cast<GLint>(binding->texture.index()));
        }
        if (m_textures.size() != textures.size() + depth.slot.specified())
            return false;

        for (const auto& binding : textures)
        {
            const auto unit = binding.texture.index();
            if (unit == depth.slot.index() || unit >= static_cast<unsigned int>(limit)
                || unit >= std::numeric_limits<unsigned int>::digits || (m_textureMask & (1u << unit)))
                return false;
            for (const auto& block : m_blocks)
                if (block.slot == unit || block.slot == binding.sampler)
                    return false;
            for (const auto& other : textures)
                if (other.sampler == unit || (&binding != &other && other.sampler == binding.sampler))
                    return false;

            m_textureMask |= 1u << unit;
            if (binding.volume)
                m_volumeMask |= 1u << unit;
        }
        m_texturesPending = true;
        return true;
    }

    bool configureBlocks(std::span<const UniformBlock> blocks, const celestia::gl::Device& device)
    {
        GLint count;
        glGetProgramiv(m_id, GL_ACTIVE_UNIFORM_BLOCKS, &count);
        if (blocks.size() != static_cast<std::size_t>(count))
            return false;
        if (blocks.empty())
            return true;

        GLint limit, maxSize;
        glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &limit);
        glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &maxSize);
        m_alignment = device.uniformBufferOffsetAlignment();
        for (const auto& block : blocks)
        {
            if (block.slot >= static_cast<GLuint>(limit) || block.name == nullptr)
                return false;
            GLuint index = glGetUniformBlockIndex(m_id, block.name);
            if (index == GL_INVALID_INDEX)
                return false;
            GLint size;
            glGetActiveUniformBlockiv(m_id, index, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
            // ANGLE can report the last member's end without trailing std140 padding.
            if (block.size < static_cast<std::size_t>(size) || block.size > static_cast<std::size_t>(maxSize))
                return false;
            for (const auto& binding : m_blocks)
            {
                if (binding.slot == block.slot || binding.index == index)
                    return false;
            }
            glUniformBlockBinding(m_id, index, block.slot);
            m_blocks.push_back({ block.slot, index, block.size });
        }
        return true;
    }

    bool bindBlock(GLuint slot, const celestia::gl::Buffer& buffer, std::size_t offset) const
    {
        for (const auto& block : m_blocks)
        {
            if (block.slot != slot)
                continue;
            if (offset % m_alignment != 0 || offset > buffer.size() || block.size > buffer.size() - offset)
                return false;
            glBindBufferRange(GL_UNIFORM_BUFFER, slot, buffer.id(), static_cast<GLintptr>(offset),
                              static_cast<GLsizeiptr>(block.size));
            return true;
        }
        return false;
    }

private:
    struct BlockBinding
    {
        GLuint slot;
        GLuint index;
        std::size_t size;
    };
    std::vector<BlockBinding> m_blocks;
    std::vector<std::pair<GLint, GLint>> m_textures;
    mutable bool m_texturesPending{};
    unsigned int m_textureMask{};
    unsigned int m_volumeMask{};
    celestia::gpu::TextureSlot m_depthTexture{};
    bool m_multisampleDepth{};
    std::size_t m_alignment{};
    int parameterSlot(const char* name) const override
    {
        const auto location = glGetUniformLocation(m_id, name);
        // Legacy uniform writes must not redirect an explicit sampler.
        for (const auto& texture : m_textures)
            if (texture.first == location)
                return -1;
        return location;
    }
    void setParameter(int slot, float value) const override { glUniform1f(slot, value); }
    void setParameter(int slot, int value) const override { glUniform1i(slot, value); }
    void setParameter(int slot, const Eigen::Vector2f& value) const override { glUniform2fv(slot, 1, value.data()); }
    void setParameter(int slot, const Eigen::Vector3f& value) const override { glUniform3fv(slot, 1, value.data()); }
    void setParameter(int slot, const Eigen::Vector4f& value) const override { glUniform4fv(slot, 1, value.data()); }
    void setParameter(int slot, const Eigen::Matrix3f& value) const override
    {
        glUniformMatrix3fv(slot, 1, GL_FALSE, value.data());
    }
    void setParameter(int slot, const Eigen::Matrix4f& value) const override
    {
        glUniformMatrix4fv(slot, 1, GL_FALSE, value.data());
    }
    void setParameter(int slot, std::span<const int> values) const override
    {
        glUniform1iv(slot, static_cast<GLsizei>(values.size()), values.data());
    }
    void setParameter(int slot, std::span<const Eigen::Vector3f> values) const override
    {
        glUniform3fv(slot, static_cast<GLsizei>(values.size()), values.front().data());
    }
    void setParameter(int slot, std::span<const Eigen::Vector4f> values) const override
    {
        glUniform4fv(slot, static_cast<GLsizei>(values.size()), values.front().data());
    }
    void setParameter(int slot, std::span<const Eigen::Matrix4f> values) const override
    {
        glUniformMatrix4fv(slot, static_cast<GLsizei>(values.size()), GL_FALSE, values.front().data());
    }

    GLuint m_id;
};

} // namespace

namespace celestia::gl
{

#if defined(GL_COMPUTE_SHADER) && !defined(__EMSCRIPTEN__)
GLuint createComputeProgram(std::string_view source)
{
    GLuint id = glCreateProgram();
    if (!id)
        return 0;
    if (attachShader(id, GL_COMPUTE_SHADER, source))
    {
        glLinkProgram(id);
        GLint linked;
        glGetProgramiv(id, GL_LINK_STATUS, &linked);
        if (linked == GL_TRUE)
            return id;
        writeShaderLog("Error linking compute program:\n{}", GetInfoLog(id));
    }
    glDeleteProgram(id);
    return 0;
}
#endif

ProgramBindings programBindings(const gpu::ShaderProgram& program)
{
    return static_cast<const GLProgram&>(program).bindings();
}

bool bindUniformBuffer(const gpu::ShaderProgram& program, unsigned int slot, const Buffer& buffer, std::size_t offset)
{
    return static_cast<const GLProgram&>(program).bindBlock(slot, buffer, offset);
}

std::unique_ptr<gpu::ShaderProgram>
Device::createShaderProgram(const gpu::ShaderProgram::Sources& bodies, gpu::ShaderProgram::Features features)
{
    std::string_view extension;
#ifdef GL_ES
    constexpr auto precision = "precision highp float;\nprecision highp sampler2DShadow;\n"sv;
    auto version = "#version 300 es\n"sv;
    if ((features.preferTextureGather || features.multisampleDepth) && gl::checkVersion(gl::GLES_3_1))
        version = "#version 310 es\n#define HAS_TEXTURE_GATHER\n"sv;
    else if (features.multisampleDepth)
        version = "#version 300 es\n#extension GL_ANGLE_texture_multisample : require\n"sv;

    if (std::any_of(bodies.outputs.begin(), bodies.outputs.end(), [](const auto& output) { return output.index != 0; }))
        extension = "#extension GL_EXT_blend_func_extended : require\n#define EXPLICIT_OUTPUT_INDEX\n"sv;
#else
    constexpr auto precision = "\n"sv;
    auto version = features.preferTextureGather && gl::checkVersion(gl::GL_4_0)
        ? "#version 400\n#define HAS_TEXTURE_GATHER\n"sv : "#version 330\n"sv;
#endif
    const auto depth = reversedDepth() ? "#define REVERSE_Z\n"sv : ""sv;
    auto vertex = fmt::format("{}{}{}{}", version, precision, depth, bodies.vertex);
    auto fragment = fmt::format("{}{}{}{}{}", version, extension, precision, depth, bodies.fragment);
    auto sources = bodies;
    sources.vertex = vertex;
    sources.fragment = fragment;
    auto program = createRawShaderProgram(sources);

#if defined(_DEBUG) || defined(DEBUG)
    constexpr bool dumpAllShaders = true;
#else
    constexpr bool dumpAllShaders = false;
#endif
    if (g_shaderLogFile != nullptr && (dumpAllShaders || !program))
    {
        *g_shaderLogFile << "Vertex shader source:\n";
        dumpShaderSource(*g_shaderLogFile, vertex);
        *g_shaderLogFile << "\nFragment shader source:\n";
        dumpShaderSource(*g_shaderLogFile, fragment);
        *g_shaderLogFile << '\n';
    }
    return program;
}

std::unique_ptr<gpu::ShaderProgram>
Device::createRawShaderProgram(const gpu::ShaderProgram::Sources& sources)
{
    GLuint id = glCreateProgram();
    if (id == 0)
    {
        writeShaderLog("Could not create shader program\n");
        return nullptr;
    }

    auto program = std::make_unique<GLProgram>(id);
    bool vertex = attachShader(id, GL_VERTEX_SHADER, sources.vertex);
    bool fragment = attachShader(id, GL_FRAGMENT_SHADER, sources.fragment);
    if (!vertex || !fragment)
        return nullptr;

    for (const auto& attribute : sources.attributes)
        glBindAttribLocation(id, attribute.location, attribute.name);
    for (const auto& output : sources.outputs)
    {
#ifdef GL_ES
        glBindFragDataLocationIndexedEXT(id, output.location, output.index, output.name);
#else
        glBindFragDataLocationIndexed(id, output.location, output.index, output.name);
#endif
    }

    glLinkProgram(id);
    GLint success;
    glGetProgramiv(id, GL_LINK_STATUS, &success);
    if (success != GL_TRUE)
    {
        writeShaderLog("Error linking shader program:\n{}", GetInfoLog(id));
        return nullptr;
    }
    if (!program->configureBlocks(sources.uniformBlocks, *this))
    {
        writeShaderLog("Uniform block layout does not match linked program\n");
        return nullptr;
    }
    if (!program->configureTextures(sources.textureSamplers, sources.depthTexture))
    {
        writeShaderLog("Texture layout does not match linked program\n");
        return nullptr;
    }
    return program;
}

} // namespace celestia::gl

namespace celestia::gpu
{

void ShaderProgram::unbind()
{
    glUseProgram(0);
}

} // namespace celestia::gpu
