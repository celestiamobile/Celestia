// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <concepts>
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>

#include <Eigen/Core>

#include <celrender/texturebinding.h>
#include <celutil/classops.h>

namespace celestia::gpu
{

template<typename T>
concept ShaderValue = std::same_as<T, float> || std::same_as<T, int> ||
                      std::same_as<T, Eigen::Vector2f> || std::same_as<T, Eigen::Vector3f> ||
                      std::same_as<T, Eigen::Vector4f> || std::same_as<T, Eigen::Matrix3f> ||
                      std::same_as<T, Eigen::Matrix4f> || std::same_as<T, std::span<const int>> ||
                      std::same_as<T, std::span<const Eigen::Vector3f>> ||
                      std::same_as<T, std::span<const Eigen::Matrix4f>>;

// Slots are relative to the bound program. Bind the supplying program before writing.
template<ShaderValue T>
class ShaderParameter
{
public:
    ShaderParameter() = default;
    bool isValid() const { return m_slot != -1; }
    void set(const T&) const;
    ShaderParameter& operator=(const T& value)
    {
        set(value);
        return *this;
    }

private:
    friend class ShaderProgram;
    explicit ShaderParameter(int slot) : m_slot(slot) {}
    int m_slot{ -1 };
};

class ShaderProgram : private util::NoMove
{
public:
    struct Attribute
    {
        unsigned int location;
        const char* name;
    };

    struct FragmentOutput
    {
        unsigned int location;
        unsigned int index;
        const char* name;
    };

    struct UniformBlock
    {
        unsigned int slot;
        const char* name;
        std::size_t size;
    };

    // GL combines these two bindings into a sampler2D on the texture unit.
    struct TextureSampler
    {
        const char* name;
        TextureSlot texture;
        unsigned int sampler;
    };

    struct Sources
    {
        std::string_view vertex;
        std::string_view fragment;
        std::span<const Attribute> attributes{};
        std::span<const FragmentOutput> outputs{};
        // One entry per active block, with its padded byte size (std140 on GL).
        std::span<const UniformBlock> uniformBlocks{};
        std::span<const TextureSampler> textureSamplers{};
    };

    struct Features
    {
        bool preferTextureGather{};
        bool multisampleDepth{};
    };

    static void unbind();
    virtual ~ShaderProgram() = default;
    virtual void use() const = 0;
    virtual void setTextureBinding(TextureBinding) const = 0;
    virtual int attribIndex(const char* name) const = 0;

    template<ShaderValue T>
    ShaderParameter<T> parameter(const char* name) const
    {
        return ShaderParameter<T>(parameterSlot(name));
    }

private:
    virtual int parameterSlot(const char* name) const = 0;
};

} // namespace celestia::gpu
