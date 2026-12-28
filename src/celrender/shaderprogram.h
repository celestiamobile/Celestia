// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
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
                      std::same_as<T, std::span<const Eigen::Vector4f>> ||
                      std::same_as<T, std::span<const Eigen::Matrix4f>>;

class ShaderProgram;

// Parameters borrow their program. Bind it before writing on immediate backends.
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
    ShaderParameter(const ShaderProgram& program, int slot) : m_program(&program), m_slot(slot) {}
    const ShaderProgram* m_program{};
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

    // GL combines these two bindings into a sampler on the texture unit.
    struct TextureSampler
    {
        const char* name;
        TextureSlot texture;
        unsigned int sampler;
        bool volume{ false };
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
        TextureBinding depthTexture{};
        TextureBinding dataTexture{};
        bool compareDepth{};
        bool sceneLight{};
        std::span<const std::uint32_t> specialization{};
        std::span<const TextureSampler> fallbackSamplers{};
        bool fallbackData{};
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
        return ShaderParameter<T>(*this, parameterSlot(name));
    }

private:
    template<ShaderValue T> friend class ShaderParameter;
    virtual int parameterSlot(const char* name) const = 0;
    virtual void setParameter(int slot, float) const = 0;
    virtual void setParameter(int slot, int) const = 0;
    virtual void setParameter(int slot, const Eigen::Vector2f&) const = 0;
    virtual void setParameter(int slot, const Eigen::Vector3f&) const = 0;
    virtual void setParameter(int slot, const Eigen::Vector4f&) const = 0;
    virtual void setParameter(int slot, const Eigen::Matrix3f&) const = 0;
    virtual void setParameter(int slot, const Eigen::Matrix4f&) const = 0;
    virtual void setParameter(int slot, std::span<const int>) const = 0;
    virtual void setParameter(int slot, std::span<const Eigen::Vector3f>) const = 0;
    virtual void setParameter(int slot, std::span<const Eigen::Vector4f>) const = 0;
    virtual void setParameter(int slot, std::span<const Eigen::Matrix4f>) const = 0;
};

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
    m_program->setParameter(m_slot, value);
}

} // namespace celestia::gpu
