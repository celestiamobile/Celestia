// glshader.cpp
//
// Copyright (C) 2001-2006, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "glshader.h"
#include "glsupport.h"

#include <cassert>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

#include <fmt/ostream.h>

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
    void use() const override { glUseProgram(m_id); }
    int attribIndex(const char* name) const override { return glGetAttribLocation(m_id, name); }

private:
    int parameterSlot(const char* name) const override { return glGetUniformLocation(m_id, name); }
    GLuint m_id;
};

} // namespace

std::ostream* g_shaderLogFile = nullptr;

namespace celestia::gpu
{

std::unique_ptr<ShaderProgram>
ShaderProgram::create(const Sources& sources)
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
    return program;
}

void ShaderProgram::unbind()
{
    glUseProgram(0);
}

template<ShaderValue T>
void ShaderParameter<T>::set(const T& value) const
{
    if (!isValid())
        return;

    if constexpr (requires { value.empty(); })
    {
        if (value.empty())
            return;
    }

    if constexpr (std::is_same_v<T, float>)
        glUniform1f(m_slot, value);
    else if constexpr (std::is_same_v<T, int>)
        glUniform1i(m_slot, value);
    else if constexpr (std::is_same_v<T, Eigen::Vector2f>)
        glUniform2fv(m_slot, 1, value.data());
    else if constexpr (std::is_same_v<T, Eigen::Vector3f>)
        glUniform3fv(m_slot, 1, value.data());
    else if constexpr (std::is_same_v<T, Eigen::Vector4f>)
        glUniform4fv(m_slot, 1, value.data());
    else if constexpr (std::is_same_v<T, Eigen::Matrix3f>)
        glUniformMatrix3fv(m_slot, 1, GL_FALSE, value.data());
    else if constexpr (std::is_same_v<T, Eigen::Matrix4f>)
        glUniformMatrix4fv(m_slot, 1, GL_FALSE, value.data());
    else if constexpr (std::is_same_v<T, std::span<const int>>)
        glUniform1iv(m_slot, static_cast<GLsizei>(value.size()), value.data());
    else if constexpr (std::is_same_v<T, std::span<const Eigen::Vector3f>>)
        glUniform3fv(m_slot, static_cast<GLsizei>(value.size()), value.front().data());
    else if constexpr (std::is_same_v<T, std::span<const Eigen::Matrix4f>>)
        glUniformMatrix4fv(m_slot, static_cast<GLsizei>(value.size()), GL_FALSE, value.front().data());
}

template class ShaderParameter<float>;
template class ShaderParameter<int>;
template class ShaderParameter<Eigen::Vector2f>;
template class ShaderParameter<Eigen::Vector3f>;
template class ShaderParameter<Eigen::Vector4f>;
template class ShaderParameter<Eigen::Matrix3f>;
template class ShaderParameter<Eigen::Matrix4f>;
template class ShaderParameter<std::span<const int>>;
template class ShaderParameter<std::span<const Eigen::Vector3f>>;
template class ShaderParameter<std::span<const Eigen::Matrix4f>>;

} // namespace celestia::gpu
