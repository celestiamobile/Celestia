// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace celestia::gpu
{

// A shader texture slot. An omitted slot preserves the current binding unit
// for legacy clients and uploads performed while resolving a texture.
class TextureSlot
{
public:
    constexpr TextureSlot() = default;
    constexpr TextureSlot(unsigned int index) : m_index(index) {}

    static void restoreDefault();
    static TextureSlot current();
    void select() const;
    constexpr unsigned int index() const { return m_index; }
    constexpr bool specified() const { return m_index != ~0u; }
    void clear2D() const;
    void clearMultisample() const;
    void clampToTransparentBorderS() const;
    void clampToEdgeS() const;

private:
    unsigned int m_index{ ~0u };
};

struct TextureBinding
{
    const char* name;
    TextureSlot slot;
};

} // namespace celestia::gpu
